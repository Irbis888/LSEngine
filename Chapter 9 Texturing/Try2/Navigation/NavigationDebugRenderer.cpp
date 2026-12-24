#include "NavigationDebugRenderer.h"

#include "d3dUtils.h"
#include "ResourceManager.h"

#include <DetourNavMesh.h>

#include <glm/gtc/matrix_transform.hpp>

#include <algorithm>
#include <array>
#include <cmath>

namespace Navigation
{
    namespace
    {
        constexpr float SurfaceOffset = 0.035f;

        glm::vec3 Point(const float* value, float heightOffset = 0.0f)
        {
            glm::vec3 result = RecastToEngine(glm::vec3(value[0], value[1], value[2]));
            result.y += heightOffset;
            return result;
        }

        glm::vec4 AreaColor(uint8_t area, float alpha)
        {
            if (area == static_cast<uint8_t>(Area::Water))
            {
                return glm::vec4(0.1f, 0.55f, 1.0f, alpha);
            }
            const float hue = static_cast<float>(area % 6);
            const float red = hue == 1.0f || hue == 2.0f || hue == 5.0f ? 0.75f : 0.15f;
            const float green = hue == 2.0f || hue == 3.0f ? 0.8f : 0.35f;
            const float blue = hue == 4.0f || hue == 5.0f ? 0.9f : 0.25f;
            return glm::vec4(red, green, blue, alpha);
        }

        void AddLine(NavigationDebugGeometry& geometry, glm::vec3 start, glm::vec3 end, glm::vec4 color)
        {
            geometry.lines.push_back(DebugVertex{ start, color });
            geometry.lines.push_back(DebugVertex{ end, color });
        }

        void AddTriangle(NavigationDebugGeometry& geometry, glm::vec3 first, glm::vec3 second,
            glm::vec3 third, glm::vec4 color)
        {
            geometry.triangles.push_back(DebugVertex{ first, color });
            geometry.triangles.push_back(DebugVertex{ second, color });
            geometry.triangles.push_back(DebugVertex{ third, color });
        }

        void AddPolyline(NavigationDebugGeometry& geometry, const std::vector<glm::vec3>& points,
            glm::vec4 color, float heightOffset)
        {
            for (size_t index = 1; index < points.size(); ++index)
            {
                glm::vec3 start = points[index - 1];
                glm::vec3 end = points[index];
                start.y += heightOffset;
                end.y += heightOffset;
                AddLine(geometry, start, end, color);
            }
        }

        void AddProjectionError(NavigationDebugGeometry& geometry, glm::vec3 requested,
            glm::vec3 projected, bool projectedValid)
        {
            constexpr glm::vec4 color(1.0f, 0.1f, 0.08f, 1.0f);
            if (projectedValid)
            {
                if (glm::distance(requested, projected) > 0.02f)
                {
                    AddLine(geometry, requested, projected, color);
                }
                return;
            }
            constexpr float extent = 0.3f;
            AddLine(geometry, requested - glm::vec3(extent, 0.0f, 0.0f),
                requested + glm::vec3(extent, 0.0f, 0.0f), color);
            AddLine(geometry, requested - glm::vec3(0.0f, extent, 0.0f),
                requested + glm::vec3(0.0f, extent, 0.0f), color);
            AddLine(geometry, requested - glm::vec3(0.0f, 0.0f, extent),
                requested + glm::vec3(0.0f, 0.0f, extent), color);
        }
    }

    void NavigationDebugRenderer::AppendNavMesh(const dtNavMesh& mesh, NavigationDebugGeometry& geometry,
        const NavigationDebugOptions& options)
    {
        for (int tileIndex = 0; tileIndex < mesh.getMaxTiles(); ++tileIndex)
        {
            const dtMeshTile* tile = mesh.getTile(tileIndex);
            if (!tile || !tile->header || !tile->verts || !tile->polys)
            {
                continue;
            }
            if (options.showTileBounds)
            {
                const glm::vec3 minimum = Point(tile->header->bmin, SurfaceOffset);
                const glm::vec3 maximum = Point(tile->header->bmax, SurfaceOffset);
                const std::array<glm::vec3, 8> corners = {
                    glm::vec3(minimum.x, minimum.y, minimum.z),
                    glm::vec3(maximum.x, minimum.y, minimum.z),
                    glm::vec3(maximum.x, minimum.y, maximum.z),
                    glm::vec3(minimum.x, minimum.y, maximum.z),
                    glm::vec3(minimum.x, maximum.y, minimum.z),
                    glm::vec3(maximum.x, maximum.y, minimum.z),
                    glm::vec3(maximum.x, maximum.y, maximum.z),
                    glm::vec3(minimum.x, maximum.y, maximum.z)
                };
                constexpr std::array<uint32_t, 24> edges = {
                    0, 1, 1, 2, 2, 3, 3, 0,
                    4, 5, 5, 6, 6, 7, 7, 4,
                    0, 4, 1, 5, 2, 6, 3, 7
                };
                constexpr glm::vec4 color(1.0f, 0.55f, 0.05f, 0.85f);
                for (size_t index = 0; index < edges.size(); index += 2)
                {
                    AddLine(geometry, corners[edges[index]], corners[edges[index + 1]], color);
                }
            }
            if (!options.showPolygons)
            {
                continue;
            }
            for (int polygonIndex = 0; polygonIndex < tile->header->polyCount; ++polygonIndex)
            {
                const dtPoly& polygon = tile->polys[polygonIndex];
                if (polygon.getType() == DT_POLYTYPE_OFFMESH_CONNECTION || polygon.vertCount < 3)
                {
                    continue;
                }
                const uint8_t area = polygon.getArea();
                const glm::vec4 fill = AreaColor(area, 0.22f);
                const glm::vec4 border = AreaColor(area, 1.0f);
                const glm::vec3 first = Point(&tile->verts[polygon.verts[0] * 3], SurfaceOffset);
                for (int vertexIndex = 1; vertexIndex + 1 < polygon.vertCount; ++vertexIndex)
                {
                    const glm::vec3 second = Point(&tile->verts[polygon.verts[vertexIndex] * 3], SurfaceOffset);
                    const glm::vec3 third = Point(&tile->verts[polygon.verts[vertexIndex + 1] * 3], SurfaceOffset);
                    AddTriangle(geometry, first, second, third, fill);
                }
                for (int vertexIndex = 0; vertexIndex < polygon.vertCount; ++vertexIndex)
                {
                    const int next = (vertexIndex + 1) % polygon.vertCount;
                    const glm::vec3 start = Point(&tile->verts[polygon.verts[vertexIndex] * 3], SurfaceOffset * 2.0f);
                    const glm::vec3 end = Point(&tile->verts[polygon.verts[next] * 3], SurfaceOffset * 2.0f);
                    AddLine(geometry, start, end, border);
                }
            }
        }
    }

    void NavigationDebugRenderer::AppendSources(const entt::registry& registry, ResourceManager& resources,
        NavigationDebugGeometry& geometry)
    {
        for (const auto entity : registry.view<TransformComponent, MeshComponent, NavMeshSourceComponent>())
        {
            const auto& source = registry.get<NavMeshSourceComponent>(entity);
            const auto& component = registry.get<MeshComponent>(entity);
            if (!source.included || !component.meshID)
            {
                continue;
            }
            const auto& mesh = resources.GetMesh(component.meshID);
            if (mesh.state != ResourceState::CpuReady && mesh.state != ResourceState::Ready)
            {
                continue;
            }
            const auto& vertices = mesh.GetVertices();
            const auto& indices = mesh.GetIndices();
            const glm::mat4 world = d3dUtils::TransformComponentToGlmWorldMatrix(
                registry.get<TransformComponent>(entity));
            const glm::vec4 color = source.area == Area::Water
                ? glm::vec4(0.1f, 0.65f, 1.0f, 0.9f) : glm::vec4(1.0f, 0.85f, 0.1f, 0.9f);
            for (size_t index = 0; index + 2 < indices.size(); index += 3)
            {
                const uint32_t first = indices[index];
                const uint32_t second = indices[index + 1];
                const uint32_t third = indices[index + 2];
                if (first >= vertices.size() || second >= vertices.size() || third >= vertices.size())
                {
                    continue;
                }
                glm::vec3 points[3] = {
                    glm::vec3(world * glm::vec4(vertices[first].Position, 1.0f)),
                    glm::vec3(world * glm::vec4(vertices[second].Position, 1.0f)),
                    glm::vec3(world * glm::vec4(vertices[third].Position, 1.0f))
                };
                for (auto& point : points)
                {
                    point.y += SurfaceOffset * 2.0f;
                }
                AddLine(geometry, points[0], points[1], color);
                AddLine(geometry, points[1], points[2], color);
                AddLine(geometry, points[2], points[0], color);
            }
        }
    }

    void NavigationDebugRenderer::AppendPath(const PathResult& path, NavigationDebugGeometry& geometry,
        const NavigationDebugOptions& options)
    {
        if (options.showCorridor)
        {
            AddPolyline(geometry, path.corridor, glm::vec4(0.8f, 0.2f, 1.0f, 1.0f), 0.16f);
        }
        if (options.showPath)
        {
            AddPolyline(geometry, path.waypoints, glm::vec4(0.1f, 1.0f, 0.25f, 1.0f), 0.24f);
        }
        if (!options.showProjectionErrors || path.status == PathStatus::Pending || path.status == PathStatus::Cancelled)
        {
            return;
        }
        AddProjectionError(geometry, path.requestedStart, path.projectedStart, path.hasProjectedStart);
        AddProjectionError(geometry, path.requestedGoal, path.projectedGoal, path.hasProjectedGoal);
    }
}
