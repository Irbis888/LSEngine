#pragma once

#include "NavigationTypes.h"

#include <cstddef>
#include <string>
#include <vector>

#include <entt/entt.hpp>
#include <glm/glm.hpp>

class ResourceManager;

namespace Navigation
{
    struct GeometryDiagnostics
    {
        size_t selectedMeshes = 0;
        size_t capturedMeshes = 0;
        size_t invalidIndices = 0;
        size_t invalidVertices = 0;
        size_t degenerateTriangles = 0;
        size_t unavailableMeshes = 0;
        std::vector<std::string> messages;
    };

    struct NavigationGeometrySnapshot
    {
        // Positions and triangle winding are already converted to Recast coordinates.
        std::vector<glm::vec3> vertices;
        std::vector<uint32_t> indices;
        std::vector<uint8_t> triangleAreas;
        // Liquid surfaces lowered by the allowed wading depth, in Recast coordinates.
        std::vector<std::array<glm::vec3, 3>> wadingLimits;
        GeometryDiagnostics diagnostics;

        bool Empty() const
        {
            return indices.empty();
        }

        size_t TriangleCount() const
        {
            return indices.size() / 3;
        }

        uint64_t Fingerprint() const;
    };

    void AppendMesh(NavigationGeometrySnapshot& snapshot, const std::vector<glm::vec3>& positions,
        const std::vector<uint32_t>& indices, const glm::mat4& worldMatrix, Area area);

    // Main thread only. The result owns all CPU data needed by bake workers.
    NavigationGeometrySnapshot CaptureGeometry(const entt::registry& registry, ResourceManager& resources);
}
