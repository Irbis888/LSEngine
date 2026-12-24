#include "RecastBuilder.h"

#include <DetourNavMeshBuilder.h>
#include <Recast.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <memory>

namespace Navigation
{
    namespace
    {
        using HeightfieldPtr = std::unique_ptr<rcHeightfield, decltype(&rcFreeHeightField)>;
        using CompactHeightfieldPtr = std::unique_ptr<rcCompactHeightfield, decltype(&rcFreeCompactHeightfield)>;
        using ContourSetPtr = std::unique_ptr<rcContourSet, decltype(&rcFreeContourSet)>;
        using PolyMeshPtr = std::unique_ptr<rcPolyMesh, decltype(&rcFreePolyMesh)>;
        using PolyMeshDetailPtr = std::unique_ptr<rcPolyMeshDetail, decltype(&rcFreePolyMeshDetail)>;

        void RecastBounds(const NavMeshRegionComponent& settings, float* minimum, float* maximum)
        {
            minimum[0] = settings.boundsMin.x;
            minimum[1] = settings.boundsMin.y;
            minimum[2] = -settings.boundsMax.z;
            maximum[0] = settings.boundsMax.x;
            maximum[1] = settings.boundsMax.y;
            maximum[2] = -settings.boundsMin.z;
        }

        bool Cancelled(const std::atomic_bool* cancellation)
        {
            return cancellation && cancellation->load(std::memory_order_relaxed);
        }

        bool FilterDeepWater(const NavigationGeometrySnapshot& snapshot, const rcConfig& configuration,
            rcContext& context, rcHeightfield& ground)
        {
            if (snapshot.wadingLimits.empty())
            {
                return true;
            }

            HeightfieldPtr limits(rcAllocHeightfield(), &rcFreeHeightField);
            if (!limits || !rcCreateHeightfield(&context, *limits, configuration.width, configuration.height,
                configuration.bmin, configuration.bmax, configuration.cs, configuration.ch))
            {
                return false;
            }
            for (const auto& triangle : snapshot.wadingLimits)
            {
                if (!rcRasterizeTriangle(&context, &triangle[0].x, &triangle[1].x, &triangle[2].x,
                    RC_WALKABLE_AREA, *limits))
                {
                    return false;
                }
            }

            for (int cell = 0; cell < ground.width * ground.height; ++cell)
            {
                const rcSpan* limit = limits->spans[cell];
                if (!limit)
                {
                    continue;
                }
                while (limit->next)
                {
                    limit = limit->next;
                }
                for (rcSpan* surface = ground.spans[cell]; surface; surface = surface->next)
                {
                    // The limit is already lowered by the allowed depth. Higher surfaces,
                    // including bridge decks, keep their original walkability.
                    if (surface->smax < limit->smax)
                    {
                        surface->area = RC_NULL_AREA;
                    }
                }
            }
            return true;
        }
    }

    TileGrid CalculateTileGrid(const NavMeshRegionComponent& settings)
    {
        float minimum[3];
        float maximum[3];
        RecastBounds(settings, minimum, maximum);
        int width = 0;
        int height = 0;
        rcCalcGridSize(minimum, maximum, settings.cellSize, &width, &height);
        const int32_t tileSize = static_cast<int32_t>(settings.tileSize);
        return TileGrid{ (width + tileSize - 1) / tileSize, (height + tileSize - 1) / tileSize };
    }

    NavigationMeshParameters CalculateMeshParameters(const NavMeshRegionComponent& settings)
    {
        NavigationMeshParameters parameters;
        float minimum[3];
        float maximum[3];
        RecastBounds(settings, minimum, maximum);
        std::copy(std::begin(minimum), std::end(minimum), parameters.origin.begin());
        parameters.tileWidth = settings.tileSize * settings.cellSize;
        parameters.tileHeight = parameters.tileWidth;
        const TileGrid grid = CalculateTileGrid(settings);
        parameters.maxTiles = static_cast<uint32_t>(grid.x * grid.z);
        return parameters;
    }

    TileBuildResult BuildTile(const NavigationGeometrySnapshot& snapshot,
        const NavMeshRegionComponent& settings, int32_t tileX, int32_t tileZ,
        uint64_t sceneGeneration, const std::atomic_bool* cancellation)
    {
        TileBuildResult result;
        result.x = tileX;
        result.z = tileZ;
        result.sceneGeneration = sceneGeneration;
        result.revision = settings.revision;
        if (Cancelled(cancellation))
        {
            result.cancelled = true;
            return result;
        }

        std::string validationError;
        if (!Validate(settings, validationError))
        {
            result.error = validationError;
            return result;
        }
        const TileGrid grid = CalculateTileGrid(settings);
        if (tileX < 0 || tileZ < 0 || tileX >= grid.x || tileZ >= grid.z)
        {
            result.error = "Navigation tile coordinate is outside the configured grid";
            return result;
        }
        if (snapshot.vertices.empty() || snapshot.indices.empty() ||
            snapshot.indices.size() % 3 != 0 || snapshot.triangleAreas.size() != snapshot.TriangleCount() ||
            snapshot.vertices.size() > static_cast<size_t>(INT32_MAX) || snapshot.TriangleCount() > static_cast<size_t>(INT32_MAX))
        {
            result.error = "Navigation geometry snapshot is malformed";
            return result;
        }

        rcConfig configuration{};
        configuration.cs = settings.cellSize;
        configuration.ch = settings.cellHeight;
        configuration.walkableSlopeAngle = settings.agentMaxSlope;
        configuration.walkableHeight = static_cast<int>(std::ceil(settings.agentHeight / settings.cellHeight));
        configuration.walkableClimb = static_cast<int>(std::floor(settings.agentMaxClimb / settings.cellHeight));
        configuration.walkableRadius = static_cast<int>(std::ceil(settings.agentRadius / settings.cellSize));
        configuration.maxEdgeLen = static_cast<int>(settings.edgeMaxLength / settings.cellSize);
        configuration.maxSimplificationError = settings.edgeMaxError;
        configuration.minRegionArea = static_cast<int>(settings.regionMinSize * settings.regionMinSize);
        configuration.mergeRegionArea = static_cast<int>(settings.regionMergeSize * settings.regionMergeSize);
        configuration.maxVertsPerPoly = static_cast<int>(settings.verticesPerPolygon);
        configuration.detailSampleDist = settings.detailSampleDistance < 0.9f
            ? 0.0f : settings.cellSize * settings.detailSampleDistance;
        configuration.detailSampleMaxError = settings.cellHeight * settings.detailSampleMaxError;
        configuration.tileSize = static_cast<int>(settings.tileSize);
        configuration.borderSize = configuration.walkableRadius + 3;
        configuration.width = configuration.tileSize + configuration.borderSize * 2;
        configuration.height = configuration.width;

        float globalMinimum[3];
        float globalMaximum[3];
        RecastBounds(settings, globalMinimum, globalMaximum);
        const float tileWidth = settings.tileSize * settings.cellSize;
        configuration.bmin[0] = globalMinimum[0] + tileX * tileWidth;
        configuration.bmin[1] = globalMinimum[1];
        configuration.bmin[2] = globalMinimum[2] + tileZ * tileWidth;
        configuration.bmax[0] = configuration.bmin[0] + tileWidth;
        configuration.bmax[1] = globalMaximum[1];
        configuration.bmax[2] = configuration.bmin[2] + tileWidth;
        configuration.bmin[0] -= configuration.borderSize * settings.cellSize;
        configuration.bmin[2] -= configuration.borderSize * settings.cellSize;
        configuration.bmax[0] += configuration.borderSize * settings.cellSize;
        configuration.bmax[2] += configuration.borderSize * settings.cellSize;

        std::vector<int> triangles(snapshot.indices.begin(), snapshot.indices.end());
        std::vector<unsigned char> areas(snapshot.triangleAreas.begin(), snapshot.triangleAreas.end());
        const float* vertices = &snapshot.vertices.front().x;
        const int vertexCount = static_cast<int>(snapshot.vertices.size());
        const int triangleCount = static_cast<int>(snapshot.TriangleCount());
        rcContext context(false);

        HeightfieldPtr heightfield(rcAllocHeightfield(), &rcFreeHeightField);
        if (!heightfield || !rcCreateHeightfield(&context, *heightfield, configuration.width, configuration.height,
            configuration.bmin, configuration.bmax, configuration.cs, configuration.ch))
        {
            result.error = "Recast could not create a heightfield";
            return result;
        }
        // Preserve source area IDs. rcMarkWalkableTriangles replaces every walkable area with RC_WALKABLE_AREA.
        rcClearUnwalkableTriangles(&context, configuration.walkableSlopeAngle, vertices, vertexCount,
            triangles.data(), triangleCount, areas.data());
        if (!rcRasterizeTriangles(&context, vertices, vertexCount, triangles.data(), areas.data(),
            triangleCount, *heightfield, configuration.walkableClimb))
        {
            result.error = "Recast triangle rasterization failed";
            return result;
        }
        if (Cancelled(cancellation))
        {
            result.cancelled = true;
            return result;
        }

        rcFilterLowHangingWalkableObstacles(&context, configuration.walkableClimb, *heightfield);
        rcFilterLedgeSpans(&context, configuration.walkableHeight, configuration.walkableClimb, *heightfield);
        rcFilterWalkableLowHeightSpans(&context, configuration.walkableHeight, *heightfield);
        if (!FilterDeepWater(snapshot, configuration, context, *heightfield))
        {
            result.error = "Recast wading depth rasterization failed";
            return result;
        }

        CompactHeightfieldPtr compact(rcAllocCompactHeightfield(), &rcFreeCompactHeightfield);
        if (!compact || !rcBuildCompactHeightfield(&context, configuration.walkableHeight,
            configuration.walkableClimb, *heightfield, *compact))
        {
            result.error = "Recast compact heightfield build failed";
            return result;
        }
        heightfield.reset();
        if (!rcErodeWalkableArea(&context, configuration.walkableRadius, *compact))
        {
            result.error = "Recast walkable-area erosion failed";
            return result;
        }
        if (!rcBuildDistanceField(&context, *compact) ||
            !rcBuildRegions(&context, *compact, configuration.borderSize,
                configuration.minRegionArea, configuration.mergeRegionArea))
        {
            result.error = "Recast watershed region build failed";
            return result;
        }
        if (Cancelled(cancellation))
        {
            result.cancelled = true;
            return result;
        }

        ContourSetPtr contours(rcAllocContourSet(), &rcFreeContourSet);
        if (!contours || !rcBuildContours(&context, *compact, configuration.maxSimplificationError,
            configuration.maxEdgeLen, *contours))
        {
            result.error = "Recast contour build failed";
            return result;
        }
        PolyMeshPtr polygonMesh(rcAllocPolyMesh(), &rcFreePolyMesh);
        if (!polygonMesh || !rcBuildPolyMesh(&context, *contours, configuration.maxVertsPerPoly, *polygonMesh))
        {
            result.error = "Recast polygon mesh build failed";
            return result;
        }
        if (polygonMesh->npolys == 0)
        {
            return result;
        }
        if (polygonMesh->npolys > 4096)
        {
            result.error = "Navigation tile exceeds 4096 polygons";
            return result;
        }
        PolyMeshDetailPtr detailMesh(rcAllocPolyMeshDetail(), &rcFreePolyMeshDetail);
        if (!detailMesh || !rcBuildPolyMeshDetail(&context, *polygonMesh, *compact,
            configuration.detailSampleDist, configuration.detailSampleMaxError, *detailMesh))
        {
            result.error = "Recast detail mesh build failed";
            return result;
        }
        if (Cancelled(cancellation))
        {
            result.cancelled = true;
            return result;
        }

        for (int index = 0; index < polygonMesh->npolys; ++index)
        {
            const uint8_t area = polygonMesh->areas[index];
            polygonMesh->flags[index] = area < AreaCount ? static_cast<unsigned short>(1u << area) : 0;
        }

        dtNavMeshCreateParams parameters{};
        parameters.verts = polygonMesh->verts;
        parameters.vertCount = polygonMesh->nverts;
        parameters.polys = polygonMesh->polys;
        parameters.polyFlags = polygonMesh->flags;
        parameters.polyAreas = polygonMesh->areas;
        parameters.polyCount = polygonMesh->npolys;
        parameters.nvp = polygonMesh->nvp;
        parameters.detailMeshes = detailMesh->meshes;
        parameters.detailVerts = detailMesh->verts;
        parameters.detailVertsCount = detailMesh->nverts;
        parameters.detailTris = detailMesh->tris;
        parameters.detailTriCount = detailMesh->ntris;
        parameters.walkableHeight = settings.agentHeight;
        parameters.walkableRadius = settings.agentRadius;
        parameters.walkableClimb = settings.agentMaxClimb;
        parameters.tileX = tileX;
        parameters.tileY = tileZ;
        parameters.tileLayer = 0;
        parameters.cs = settings.cellSize;
        parameters.ch = settings.cellHeight;
        parameters.buildBvTree = true;
        std::memcpy(parameters.bmin, polygonMesh->bmin, sizeof(parameters.bmin));
        std::memcpy(parameters.bmax, polygonMesh->bmax, sizeof(parameters.bmax));

        unsigned char* tileData = nullptr;
        int tileDataSize = 0;
        if (!dtCreateNavMeshData(&parameters, &tileData, &tileDataSize) || !tileData || tileDataSize <= 0)
        {
            result.error = "Detour tile data creation failed";
            return result;
        }
        result.data.assign(tileData, tileData + tileDataSize);
        dtFree(tileData);
        return result;
    }
}
