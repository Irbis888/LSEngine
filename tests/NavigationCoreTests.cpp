#include "Navigation/NavMeshAsset.h"
#include "Navigation/NavigationDebugRenderer.h"
#include "Navigation/NavigationGeometry.h"
#include "Navigation/RecastBuilder.h"
#include "ResourceManager.h"

#include <DetourNavMesh.h>
#include <DetourNavMeshQuery.h>

#include <glm/gtc/matrix_transform.hpp>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>

// CaptureGeometry is not exercised by this CPU-only runner. This stub satisfies its object-file reference.
Mesh& ResourceManager::GetMesh(MeshID)
{
    static Mesh mesh;
    return mesh;
}

namespace
{
    void Check(bool condition, const char* message)
    {
        if (!condition)
        {
            throw std::runtime_error(message);
        }
    }

    bool Near(glm::vec3 left, glm::vec3 right, float epsilon = 0.001f)
    {
        return glm::length(left - right) <= epsilon;
    }

    std::vector<char> ReadBytes(const std::filesystem::path& file)
    {
        std::ifstream stream(file, std::ios::binary);
        return std::vector<char>(std::istreambuf_iterator<char>(stream), std::istreambuf_iterator<char>());
    }

    void AddFloor(Navigation::NavigationGeometrySnapshot& snapshot, float halfSize = 8.0f)
    {
        const std::vector<glm::vec3> positions = {
            { -halfSize, 0.0f, -halfSize }, { -halfSize, 0.0f, halfSize },
            { halfSize, 0.0f, halfSize }, { halfSize, 0.0f, -halfSize }
        };
        const std::vector<uint32_t> indices = { 0, 1, 2, 0, 2, 3 };
        Navigation::AppendMesh(snapshot, positions, indices, glm::mat4(1.0f), Navigation::Area::Walkable);
    }

    void AddWall(Navigation::NavigationGeometrySnapshot& snapshot)
    {
        const std::vector<glm::vec3> positions = {
            { 0.0f, 0.0f, -4.0f }, { 0.0f, 2.0f, -4.0f },
            { 0.0f, 2.0f, 4.0f }, { 0.0f, 0.0f, 4.0f }
        };
        const std::vector<uint32_t> indices = { 0, 1, 2, 0, 2, 3 };
        Navigation::AppendMesh(snapshot, positions, indices, glm::mat4(1.0f), Navigation::Area::Walkable);
    }

    Navigation::NavMeshRegionComponent Settings()
    {
        Navigation::NavMeshRegionComponent settings;
        settings.boundsMin = glm::vec3(-8.0f, -1.0f, -8.0f);
        settings.boundsMax = glm::vec3(8.0f, 4.0f, 8.0f);
        settings.cellSize = 0.2f;
        settings.cellHeight = 0.1f;
        settings.tileSize = 40;
        settings.agentRadius = 0.2f;
        settings.agentHeight = 1.8f;
        settings.agentMaxClimb = 0.3f;
        settings.regionMinSize = 2.0f;
        settings.regionMergeSize = 4.0f;
        settings.assetPath = "Assets/Navigation/Test.lsnavmesh";
        return settings;
    }

    std::vector<Navigation::NavigationTileData> BuildTiles(
        const Navigation::NavigationGeometrySnapshot& snapshot,
        const Navigation::NavMeshRegionComponent& settings)
    {
        const auto grid = Navigation::CalculateTileGrid(settings);
        std::vector<Navigation::NavigationTileData> tiles;
        for (int32_t z = 0; z < grid.z; ++z)
        {
            for (int32_t x = 0; x < grid.x; ++x)
            {
                auto result = Navigation::BuildTile(snapshot, settings, x, z, 7);
                Check(result.error.empty(), result.error.c_str());
                Check(!result.cancelled, "Unexpected tile cancellation");
                if (!result.data.empty())
                {
                    Navigation::NavigationTileData tile;
                    tile.x = x;
                    tile.z = z;
                    tile.data = std::move(result.data);
                    tiles.push_back(std::move(tile));
                }
            }
        }
        return tiles;
    }

    std::unique_ptr<dtNavMesh> CreateMesh(const Navigation::NavMeshRegionComponent& settings,
        std::vector<Navigation::NavigationTileData>& tiles)
    {
        const auto source = Navigation::CalculateMeshParameters(settings);
        dtNavMeshParams parameters{};
        std::copy(source.origin.begin(), source.origin.end(), parameters.orig);
        parameters.tileWidth = source.tileWidth;
        parameters.tileHeight = source.tileHeight;
        parameters.maxTiles = static_cast<int>(source.maxTiles);
        parameters.maxPolys = static_cast<int>(source.maxPolygons);
        auto mesh = std::make_unique<dtNavMesh>();
        Check(dtStatusSucceed(mesh->init(&parameters)), "dtNavMesh::init failed");
        for (auto& tile : tiles)
        {
            const int size = static_cast<int>(tile.data.size());
            auto* data = static_cast<unsigned char*>(dtAlloc(size, DT_ALLOC_PERM));
            Check(data != nullptr, "dtAlloc failed");
            std::memcpy(data, tile.data.data(), tile.data.size());
            dtTileRef reference = 0;
            const dtStatus status = mesh->addTile(data, size, DT_TILE_FREE_DATA, 0, &reference);
            Check(dtStatusSucceed(status) && reference != 0, "dtNavMesh::addTile failed");
            tile.reference = reference;
        }
        return mesh;
    }

    void TestCoordinatesAndWinding()
    {
        Navigation::NavigationGeometrySnapshot snapshot;
        AddFloor(snapshot, 2.0f);
        Check(snapshot.TriangleCount() == 2, "Floor was not captured");
        Check(Near(snapshot.vertices[0], glm::vec3(-2.0f, 0.0f, 2.0f)), "Z reflection failed");
        Check(snapshot.indices[0] == 0 && snapshot.indices[1] == 2 && snapshot.indices[2] == 1,
            "Handedness winding was not reversed");
        const glm::vec3 normal = glm::normalize(glm::cross(
            snapshot.vertices[snapshot.indices[1]] - snapshot.vertices[snapshot.indices[0]],
            snapshot.vertices[snapshot.indices[2]] - snapshot.vertices[snapshot.indices[0]]));
        Check(Near(normal, glm::vec3(0.0f, 1.0f, 0.0f)), "Floor normal points down");

        Navigation::NavigationGeometrySnapshot negative;
        const std::vector<glm::vec3> positions = {
            { -2.0f, 0.0f, -2.0f }, { -2.0f, 0.0f, 2.0f }, { 2.0f, 0.0f, 2.0f }
        };
        Navigation::AppendMesh(negative, positions, { 0, 1, 2 }, glm::scale(glm::mat4(1.0f),
            glm::vec3(-1.0f, 1.0f, 1.0f)), Navigation::Area::Water);
        Check(negative.indices[1] == 1 && negative.indices[2] == 2, "Negative scale did not restore winding");
        const glm::vec3 negativeNormal = glm::normalize(glm::cross(
            negative.vertices[negative.indices[1]] - negative.vertices[negative.indices[0]],
            negative.vertices[negative.indices[2]] - negative.vertices[negative.indices[0]]));
        Check(Near(negativeNormal, glm::vec3(0.0f, 1.0f, 0.0f)), "Negative-scale normal points down");
        Check(negative.triangleAreas[0] == static_cast<uint8_t>(Navigation::Area::Water), "Water area was lost");

        Navigation::NavigationGeometrySnapshot transforms;
        const glm::mat4 world = glm::translate(glm::mat4(1.0f), glm::vec3(2.0f, 3.0f, 4.0f)) *
            glm::rotate(glm::mat4(1.0f), 0.4f, glm::vec3(0.0f, 1.0f, 0.0f)) *
            glm::scale(glm::mat4(1.0f), glm::vec3(2.0f, 1.0f, 0.5f));
        Navigation::AppendMesh(transforms, positions, { 0, 1, 2 }, world, Navigation::Area::Walkable);
        const glm::vec3 expected = Navigation::EngineToRecast(glm::vec3(world * glm::vec4(positions[1], 1.0f)));
        Check(Near(transforms.vertices[1], expected), "TRS transform failed");

        Navigation::NavigationGeometrySnapshot invalid;
        Navigation::AppendMesh(invalid, positions, { 0, 1, 99, 0, 0, 0 }, glm::mat4(1.0f),
            Navigation::Area::Walkable);
        Check(invalid.diagnostics.invalidIndices == 1 && invalid.diagnostics.degenerateTriangles == 1,
            "Invalid geometry diagnostics failed");
    }

    void TestBuildQueryAndAsset(const std::filesystem::path& output)
    {
        Navigation::NavigationGeometrySnapshot snapshot;
        AddFloor(snapshot);
        auto settings = Settings();
        auto tiles = BuildTiles(snapshot, settings);
        Check(!tiles.empty(), "Walkable plane produced no navmesh tiles");
        auto mesh = CreateMesh(settings, tiles);
        dtNavMeshQuery query;
        Check(dtStatusSucceed(query.init(mesh.get(), 4096)), "dtNavMeshQuery::init failed");
        dtQueryFilter filter;
        filter.setIncludeFlags(Navigation::DefaultAreaFlags);
        for (size_t index = 0; index < Navigation::AreaCount; ++index)
        {
            filter.setAreaCost(static_cast<int>(index), settings.areaCosts[index]);
        }
        const glm::vec3 start = Navigation::EngineToRecast(glm::vec3(-5.0f, 0.0f, 0.0f));
        const glm::vec3 goal = Navigation::EngineToRecast(glm::vec3(5.0f, 0.0f, 0.0f));
        const glm::vec3 extents(2.0f, 4.0f, 2.0f);
        dtPolyRef startReference = 0;
        dtPolyRef goalReference = 0;
        glm::vec3 nearestStart;
        glm::vec3 nearestGoal;
        Check(dtStatusSucceed(query.findNearestPoly(&start.x, &extents.x, &filter, &startReference, &nearestStart.x)) &&
            startReference != 0, "Start projection failed");
        Check(dtStatusSucceed(query.findNearestPoly(&goal.x, &extents.x, &filter, &goalReference, &nearestGoal.x)) &&
            goalReference != 0, "Goal projection failed");
        dtPolyRef corridor[256];
        int corridorCount = 0;
        Check(dtStatusSucceed(query.findPath(startReference, goalReference, &nearestStart.x, &nearestGoal.x,
            &filter, corridor, &corridorCount, 256)) && corridorCount > 0, "Detour A* failed");
        float straight[256 * 3];
        int straightCount = 0;
        Check(dtStatusSucceed(query.findStraightPath(&nearestStart.x, &nearestGoal.x, corridor, corridorCount,
            straight, nullptr, nullptr, &straightCount, 256)) && straightCount == 2,
            "Funnel added points on a straight floor");

        Navigation::NavigationDebugGeometry debug;
        Navigation::NavigationDebugOptions options;
        Navigation::NavigationDebugRenderer::AppendNavMesh(*mesh, debug, options);
        Check(!debug.triangles.empty() && debug.triangles.size() % 3 == 0,
            "Navigation debug polygons are malformed");
        Check(!debug.lines.empty() && debug.lines.size() % 2 == 0,
            "Navigation debug lines are malformed");
        Navigation::PathResult debugPath;
        debugPath.status = Navigation::PathStatus::Complete;
        debugPath.corridor = { glm::vec3(-5.0f, 0.0f, 0.0f), glm::vec3(5.0f, 0.0f, 0.0f) };
        debugPath.waypoints = debugPath.corridor;
        debugPath.requestedStart = glm::vec3(-5.0f, 1.0f, 0.0f);
        debugPath.requestedGoal = glm::vec3(5.0f, 1.0f, 0.0f);
        debugPath.projectedStart = debugPath.corridor.front();
        debugPath.projectedGoal = debugPath.corridor.back();
        debugPath.hasProjectedStart = true;
        debugPath.hasProjectedGoal = true;
        const size_t polygonLineCount = debug.lines.size();
        Navigation::NavigationDebugRenderer::AppendPath(debugPath, debug, options);
        Check(debug.lines.size() >= polygonLineCount + 8, "Path or projection debug lines are missing");

        Navigation::NavMeshAssetData asset;
        asset.settings = settings;
        asset.meshParameters = Navigation::CalculateMeshParameters(settings);
        asset.geometryFingerprint = snapshot.Fingerprint();
        asset.tiles = tiles;
        std::string error;
        const auto file = output / "roundtrip.lsnavmesh";
        Check(Navigation::NavMeshAsset::Save(file, asset, error), error.c_str());
        Navigation::NavMeshAssetData loaded;
        Check(Navigation::NavMeshAsset::Load(file, loaded, error), error.c_str());
        Check(loaded.settings.revision == settings.revision && loaded.geometryFingerprint == asset.geometryFingerprint &&
            loaded.tiles.size() == tiles.size(), "Asset round-trip changed data");
        for (size_t index = 0; index < tiles.size(); ++index)
        {
            Check(loaded.tiles[index].data == tiles[index].data, "Asset payload round-trip failed");
        }

        auto damaged = ReadBytes(file);
        Check(!damaged.empty(), "Could not read test asset");
        damaged.back() = static_cast<char>(damaged.back() ^ 1);
        const auto damagedFile = output / "damaged.lsnavmesh";
        {
            std::ofstream stream(damagedFile, std::ios::binary | std::ios::trunc);
            stream.write(damaged.data(), static_cast<std::streamsize>(damaged.size()));
        }
        Navigation::NavMeshAssetData unchanged;
        unchanged.geometryFingerprint = 123456;
        Check(!Navigation::NavMeshAsset::Load(damagedFile, unchanged, error), "Damaged payload was accepted");
        Check(unchanged.geometryFingerprint == 123456, "Failed load partially replaced output");

        const auto truncatedFile = output / "truncated.lsnavmesh";
        {
            std::ofstream stream(truncatedFile, std::ios::binary | std::ios::trunc);
            stream.write(damaged.data(), static_cast<std::streamsize>(damaged.size() / 2));
        }
        Check(!Navigation::NavMeshAsset::Load(truncatedFile, unchanged, error), "Truncated asset was accepted");

        auto wrongVersion = ReadBytes(file);
        wrongVersion[8] = 99;
        const auto versionFile = output / "wrong-version.lsnavmesh";
        {
            std::ofstream stream(versionFile, std::ios::binary | std::ios::trunc);
            stream.write(wrongVersion.data(), static_cast<std::streamsize>(wrongVersion.size()));
        }
        Check(!Navigation::NavMeshAsset::Load(versionFile, unchanged, error), "Wrong asset version was accepted");
    }

    void TestWallAndCancellation()
    {
        Navigation::NavigationGeometrySnapshot snapshot;
        AddFloor(snapshot);
        AddWall(snapshot);
        const auto settings = Settings();
        const auto tiles = BuildTiles(snapshot, settings);
        Check(!tiles.empty(), "Wall scene produced no navmesh");
        std::atomic_bool cancelled = true;
        const auto result = Navigation::BuildTile(snapshot, settings, 0, 0, 7, &cancelled);
        Check(result.cancelled && result.data.empty(), "Cancellation did not stop tile build");
    }
}

int main(int argc, char** argv)
{
    try
    {
        Check(argc == 2, "Output directory argument is required");
        const std::filesystem::path output = argv[1];
        std::filesystem::create_directories(output);
        TestCoordinatesAndWinding();
        TestBuildQueryAndAsset(output);
        TestWallAndCancellation();
        std::cout << "NAVIGATION_CORE_TESTS_PASS\n";
        return 0;
    }
    catch (const std::exception& error)
    {
        std::cerr << "Navigation test failure: " << error.what() << '\n';
        return 1;
    }
}
