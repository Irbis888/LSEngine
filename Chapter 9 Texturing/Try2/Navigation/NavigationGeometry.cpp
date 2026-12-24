#include "NavigationGeometry.h"

#include "ResourceManager.h"
#include "d3dUtils.h"

#include <bit>
#include <cmath>
#include <cstring>
#include <stdexcept>

namespace Navigation
{
    namespace
    {
        bool Finite(glm::vec3 value)
        {
            return std::isfinite(value.x) && std::isfinite(value.y) && std::isfinite(value.z);
        }

        void HashBytes(uint64_t& hash, const void* data, size_t size)
        {
            const auto* bytes = static_cast<const uint8_t*>(data);
            for (size_t index = 0; index < size; ++index)
            {
                hash ^= bytes[index];
                hash *= 1099511628211ull;
            }
        }

        template<typename T>
        void HashValues(uint64_t& hash, const std::vector<T>& values)
        {
            static_assert(std::is_trivially_copyable_v<T>);
            HashBytes(hash, values.data(), values.size() * sizeof(T));
        }
    }

    uint64_t NavigationGeometrySnapshot::Fingerprint() const
    {
        uint64_t hash = 1469598103934665603ull;
        HashValues(hash, vertices);
        HashValues(hash, indices);
        HashValues(hash, triangleAreas);
        return hash;
    }

    void AppendMesh(NavigationGeometrySnapshot& snapshot, const std::vector<glm::vec3>& positions,
        const std::vector<uint32_t>& indices, const glm::mat4& worldMatrix, Area area)
    {
        const uint32_t baseVertex = static_cast<uint32_t>(snapshot.vertices.size());
        std::vector<bool> validPositions(positions.size(), true);
        for (size_t index = 0; index < positions.size(); ++index)
        {
            const glm::vec4 world = worldMatrix * glm::vec4(positions[index], 1.0f);
            const glm::vec3 converted = EngineToRecast(glm::vec3(world));
            validPositions[index] = Finite(converted);
            if (!validPositions[index])
            {
                ++snapshot.diagnostics.invalidVertices;
            }
            snapshot.vertices.push_back(validPositions[index] ? converted : glm::vec3(0.0f));
        }

        const bool negativeScale = glm::determinant(glm::mat3(worldMatrix)) < 0.0f;
        const uint8_t areaId = static_cast<uint8_t>(area);
        for (size_t offset = 0; offset + 2 < indices.size(); offset += 3)
        {
            const uint32_t first = indices[offset];
            const uint32_t second = indices[offset + 1];
            const uint32_t third = indices[offset + 2];
            if (first >= positions.size() || second >= positions.size() || third >= positions.size())
            {
                ++snapshot.diagnostics.invalidIndices;
                continue;
            }
            if (!validPositions[first] || !validPositions[second] || !validPositions[third])
            {
                continue;
            }
            const glm::vec3& a = snapshot.vertices[baseVertex + first];
            const glm::vec3& b = snapshot.vertices[baseVertex + second];
            const glm::vec3& c = snapshot.vertices[baseVertex + third];
            const glm::vec3 cross = glm::cross(b - a, c - a);
            if (!Finite(cross) || glm::dot(cross, cross) <= 1.0e-12f)
            {
                ++snapshot.diagnostics.degenerateTriangles;
                continue;
            }
            snapshot.indices.push_back(baseVertex + first);
            // Reflecting Z reverses handedness. Negative world scale reverses it again.
            if (negativeScale)
            {
                snapshot.indices.push_back(baseVertex + second);
                snapshot.indices.push_back(baseVertex + third);
            }
            else
            {
                snapshot.indices.push_back(baseVertex + third);
                snapshot.indices.push_back(baseVertex + second);
            }
            snapshot.triangleAreas.push_back(areaId);
        }
        if (indices.size() % 3 != 0)
        {
            ++snapshot.diagnostics.invalidIndices;
        }
    }

    NavigationGeometrySnapshot CaptureGeometry(const entt::registry& registry, ResourceManager& resources)
    {
        ZoneScopedN("Navigation geometry snapshot");
        NavigationGeometrySnapshot snapshot;
        for (const auto entity : registry.view<MeshComponent, NavMeshSourceComponent>())
        {
            const auto& source = registry.get<NavMeshSourceComponent>(entity);
            if (!source.included)
            {
                continue;
            }
            ++snapshot.diagnostics.selectedMeshes;
            const auto area = static_cast<uint8_t>(source.area);
            if (area == static_cast<uint8_t>(Area::Null) || area >= AreaCount)
            {
                snapshot.diagnostics.messages.push_back("Navigation source has an invalid area; entity skipped");
                continue;
            }
            const auto* transform = registry.try_get<TransformComponent>(entity);
            if (!transform)
            {
                snapshot.diagnostics.messages.push_back("Navigation source requires TransformComponent; entity skipped");
                continue;
            }
            const auto& component = registry.get<MeshComponent>(entity);
            if (!component.meshID)
            {
                ++snapshot.diagnostics.unavailableMeshes;
                snapshot.diagnostics.messages.push_back("Navigation source has no mesh ID; entity skipped");
                continue;
            }
            try
            {
                const auto& mesh = resources.GetMesh(component.meshID);
                if (mesh.state != ResourceState::CpuReady && mesh.state != ResourceState::Ready)
                {
                    ++snapshot.diagnostics.unavailableMeshes;
                    snapshot.diagnostics.messages.push_back("Navigation mesh is not CPU-ready: " + mesh.error);
                    continue;
                }
                std::vector<glm::vec3> positions;
                positions.reserve(mesh.GetVertices().size());
                for (const auto& vertex : mesh.GetVertices())
                {
                    positions.push_back(vertex.Position);
                }
                AppendMesh(snapshot, positions, mesh.GetIndices(),
                    d3dUtils::TransformComponentToGlmWorldMatrix(*transform), source.area);
                ++snapshot.diagnostics.capturedMeshes;
            }
            catch (const std::exception& error)
            {
                ++snapshot.diagnostics.unavailableMeshes;
                snapshot.diagnostics.messages.push_back(std::string("Navigation mesh capture failed: ") + error.what());
            }
        }
        return snapshot;
    }
}
