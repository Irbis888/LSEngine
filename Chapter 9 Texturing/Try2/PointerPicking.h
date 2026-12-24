#pragma once

#include "ResourceManager.h"
#include "d3dUtils.h"
#include "TerrainSystem.h"
#include <glm/gtc/constants.hpp>
#include <cmath>
#include <limits>

namespace PointerPicking
{
    struct Ray
    {
        glm::vec3 origin;
        glm::vec3 direction;
        float nearDistance;
        float farDistance;
    };

    inline bool Finite(glm::vec3 value)
    {
        return std::isfinite(value.x) && std::isfinite(value.y) && std::isfinite(value.z);
    }

    inline glm::vec3 CameraDirection(const ViewportPointer& pointer, const CameraComponent& camera,
        const TransformComponent& transform, float& distanceScale)
    {
        const auto uv = pointer.viewportUV;
        const float tangent = std::tan(camera.fov * 0.5f);
        const glm::vec3 localDirection((uv.x * 2.0f - 1.0f) * tangent * pointer.aspectRatio,
            (1.0f - uv.y * 2.0f) * tangent, 1.0f);
        const auto rotation = DirectX::XMMatrixRotationRollPitchYaw(
            transform.rotation.x, transform.rotation.y, transform.rotation.z);
        const auto viewDirection = DirectX::XMVectorSet(localDirection.x, localDirection.y, localDirection.z, 0.0f);
        const auto direction = DirectX::XMVector3Normalize(DirectX::XMVector3TransformNormal(viewDirection, rotation));
        DirectX::XMFLOAT3 worldDirection;
        DirectX::XMStoreFloat3(&worldDirection, direction);
        distanceScale = glm::length(localDirection);
        return {worldDirection.x, worldDirection.y, worldDirection.z};
    }

    inline std::optional<Ray> MakeRay(const ViewportPointer& pointer, const CameraComponent& camera,
        const TransformComponent& transform)
    {
        const auto uv = pointer.viewportUV;
        if (!(uv.x >= 0.0f && uv.x < 1.0f && uv.y >= 0.0f && uv.y < 1.0f &&
            std::isfinite(pointer.aspectRatio) && pointer.aspectRatio > 0.0f &&
            camera.fov > 0.0f && camera.fov < glm::pi<float>() && camera.nearZ > 0.0f &&
            camera.farZ > camera.nearZ && std::isfinite(camera.farZ)) ||
            !Finite(transform.position) || !Finite(transform.rotation))
        {
            return std::nullopt;
        }
        float distanceScale = 0.0f;
        const glm::vec3 direction = CameraDirection(pointer, camera, transform, distanceScale);
        const Ray ray{transform.position, direction,
            camera.nearZ * distanceScale, camera.farZ * distanceScale};
        if (!Finite(ray.direction) || !std::isfinite(ray.farDistance))
        {
            return std::nullopt;
        }
        return ray;
    }

    inline bool IntersectsBounds(const Ray& ray, glm::vec3 minimum, glm::vec3 maximum, float closest)
    {
        float entry = ray.nearDistance;
        float exit = closest;
        for (int axis = 0; axis < 3; ++axis)
        {
            if (ray.direction[axis] == 0.0f)
            {
                if (ray.origin[axis] < minimum[axis] || ray.origin[axis] > maximum[axis])
                {
                    return false;
                }
                continue;
            }
            const float first = (minimum[axis] - ray.origin[axis]) / ray.direction[axis];
            const float second = (maximum[axis] - ray.origin[axis]) / ray.direction[axis];
            entry = (std::max)(entry, (std::min)(first, second));
            exit = (std::min)(exit, (std::max)(first, second));
            if (entry > exit)
            {
                return false;
            }
        }
        return true;
    }

    struct TriangleHit
    {
        float distance;
        glm::vec2 barycentric;
    };

    inline std::optional<TriangleHit> IntersectTriangle(const Ray& ray, glm::vec3 first, glm::vec3 second,
        glm::vec3 third, bool twoSided, bool mirrored, float closest)
    {
        const glm::vec3 edgeFirst = second - first;
        const glm::vec3 edgeSecond = third - first;
        const glm::vec3 perpendicular = glm::cross(ray.direction, edgeSecond);
        const float determinant = glm::dot(edgeFirst, perpendicular);
        const float tolerance = 1.0e-7f * glm::length(edgeFirst) * glm::length(perpendicular);
        if (!std::isfinite(determinant) || std::abs(determinant) <= tolerance ||
            (!twoSided && (mirrored ? determinant >= 0.0f : determinant <= 0.0f)))
        {
            return std::nullopt;
        }
        const glm::vec3 offset = ray.origin - first;
        const float horizontal = glm::dot(offset, perpendicular) / determinant;
        const glm::vec3 crossOffset = glm::cross(offset, edgeFirst);
        const float vertical = glm::dot(ray.direction, crossOffset) / determinant;
        const float distance = glm::dot(edgeSecond, crossOffset) / determinant;
        if (!(horizontal >= 0.0f && vertical >= 0.0f && horizontal + vertical <= 1.0f &&
            distance >= ray.nearDistance && distance <= closest && std::isfinite(distance)))
        {
            return std::nullopt;
        }
        return TriangleHit{distance, {horizontal, vertical}};
    }

    inline glm::vec3 VertexPosition(const Vertex& vertex, std::span<const SkinMatrix> palette)
    {
        if (palette.empty() || vertex.JointWeights.x <= 0.0f)
        {
            return vertex.Position;
        }
        glm::vec3 position(0.0f);
        for (int influence = 0; influence < 4; ++influence)
        {
            const auto joint = vertex.JointIndices[influence];
            const float weight = vertex.JointWeights[influence];
            if (weight > 0.0f && joint < palette.size())
            {
                position += weight * glm::vec3(palette[joint].transform * glm::vec4(vertex.Position, 1.0f));
            }
        }
        return position;
    }

    // The standard surface sampler wraps UVs. Sample the base level for common RGBA8 images;
    // other formats conservatively retain their geometry rather than pretending to decode it.
    inline float TextureAlpha(const Texture* texture, glm::vec2 uv)
    {
        if (!texture || texture->state != ResourceState::Ready || !std::isfinite(uv.x) || !std::isfinite(uv.y))
        {
            return 1.0f;
        }
        const auto& image = texture->imageData;
        if (!image.width || !image.height || image.subresources.empty() ||
            (image.format != DXGI_FORMAT_R8G8B8A8_UNORM && image.format != DXGI_FORMAT_R8G8B8A8_UNORM_SRGB &&
             image.format != DXGI_FORMAT_B8G8R8A8_UNORM && image.format != DXGI_FORMAT_B8G8R8A8_UNORM_SRGB))
        {
            return 1.0f;
        }
        const glm::vec2 pixel = glm::fract(uv) * glm::vec2(image.width, image.height) - 0.5f;
        const glm::ivec2 base(glm::floor(pixel));
        const auto& resource = image.subresources.front();
        const auto sample = [&](int x, int y)
        {
            const int width = static_cast<int>(image.width);
            const int height = static_cast<int>(image.height);
            const int wrappedX = (x % width + width) % width;
            const int wrappedY = (y % height + height) % height;
            const size_t index = resource.offset + size_t(wrappedY) * resource.rowPitch + size_t(wrappedX) * 4 + 3;
            return index < image.pixels.size() ? image.pixels[index] / 255.0f : 1.0f;
        };
        const glm::vec2 fraction = glm::fract(pixel);
        return glm::mix(glm::mix(sample(base.x, base.y), sample(base.x + 1, base.y), fraction.x),
            glm::mix(sample(base.x, base.y + 1), sample(base.x + 1, base.y + 1), fraction.x), fraction.y);
    }

    inline bool MaterialVisible(const Material* material, const ResourceManager& resources, glm::vec2 uv)
    {
        if (!material || !material->base || material->base->mode == SurfaceMode::Opaque)
        {
            return true;
        }
        const auto& parameters = material->parameters;
        const float alpha = parameters.baseColor.a * TextureAlpha(resources.TryGetTexture(parameters.albedo),
            uv * parameters.uvScale + parameters.uvOffset);
        return material->base->mode == SurfaceMode::Masked ? alpha >= parameters.alphaCutoff : alpha > 0.0f;
    }

    inline entt::entity PickMeshes(entt::registry& registry, ResourceManager& resources, const Ray& ray,
        float& closest, entt::entity ground = entt::null)
    {
        entt::entity hovered = entt::null;
        for (const auto entity : registry.view<TransformComponent, MeshComponent>())
        {
            if (ground != entt::null && entity != ground)
            {
                continue;
            }
            const auto& component = registry.get<MeshComponent>(entity);
            auto* mesh = resources.TryGetMesh(component.meshID);
            if (!mesh || (mesh->state != ResourceState::Ready && !(mesh->isPrimitive && mesh->state == ResourceState::CpuReady)))
            {
                continue;
            }
            const auto& vertices = mesh->GetVertices();
            const auto& indices = mesh->GetIndices();
            const auto& transform = registry.get<TransformComponent>(entity);
            if (vertices.empty() || !Finite(transform.position) || !Finite(transform.rotation) || !Finite(transform.scale) ||
                transform.scale.x == 0.0f || transform.scale.y == 0.0f || transform.scale.z == 0.0f)
            {
                continue;
            }
            const glm::mat4 world = d3dUtils::TransformComponentToGlmWorldMatrix(transform);
            const glm::mat4 inverse = glm::inverse(world);
            // Do not normalize the local direction: its parameter remains world-space distance.
            const Ray local{glm::vec3(inverse * glm::vec4(ray.origin, 1.0f)),
                glm::vec3(inverse * glm::vec4(ray.direction, 0.0f)), ray.nearDistance, ray.farDistance};
            if (!Finite(local.origin) || !Finite(local.direction))
            {
                continue;
            }
            std::span<const SkinMatrix> palette;
            if (mesh->animation)
            {
                const auto* player = registry.try_get<AnimationComponent>(entity);
                palette = player && player->poseMesh == component.meshID && !player->palette.empty()
                    ? std::span<const SkinMatrix>(player->palette)
                    : std::span<const SkinMatrix>(mesh->animation->bindPalette);
            }
            if (palette.empty())
            {
                if (!mesh->pickingBounds)
                {
                    glm::vec3 minimum = vertices.front().Position;
                    glm::vec3 maximum = minimum;
                    for (const auto& vertex : vertices)
                    {
                        minimum = glm::min(minimum, vertex.Position);
                        maximum = glm::max(maximum, vertex.Position);
                    }
                    mesh->pickingBounds = AABB{(minimum + maximum) * 0.5f, (maximum - minimum) * 0.5f};
                }
                if (!IntersectsBounds(local, mesh->pickingBounds->Min(), mesh->pickingBounds->Max(), closest))
                {
                    continue;
                }
            }
            const bool mirrored = (transform.scale.x < 0.0f) ^ (transform.scale.y < 0.0f) ^ (transform.scale.z < 0.0f);
            const auto* overrideMaterial = registry.try_get<MaterialComponent>(entity);
            for (auto& submesh : mesh->submeshes)
            {
                const MaterialID materialID = overrideMaterial && overrideMaterial->material ? overrideMaterial->material :
                    (component.inlineMaterial ? component.inlineMaterial : submesh.material);
                const auto* material = resources.TryGetMaterial(materialID);
                const bool twoSided = material && material->base && material->base->twoSided;
                const size_t end = (std::min)(indices.size(), size_t(submesh.indexOffset) + submesh.indexCount);
                if (ground != entt::null)
                {
                    if (material && material->base && material->base->renderState.blendEnabled)
                    {
                        continue;
                    }
                    if (palette.empty() && !submesh.pickingBounds && submesh.indexOffset < end &&
                        indices[submesh.indexOffset] < vertices.size())
                    {
                        glm::vec3 minimum = vertices[indices[submesh.indexOffset]].Position;
                        glm::vec3 maximum = minimum;
                        for (size_t index = submesh.indexOffset; index < end; ++index)
                        {
                            if (indices[index] < vertices.size())
                            {
                                const auto position = vertices[indices[index]].Position;
                                minimum = glm::min(minimum, position);
                                maximum = glm::max(maximum, position);
                            }
                        }
                        submesh.pickingBounds = AABB{(minimum + maximum) * 0.5f, (maximum - minimum) * 0.5f};
                    }
                    if (palette.empty() && submesh.pickingBounds &&
                        !IntersectsBounds(local, submesh.pickingBounds->Min(), submesh.pickingBounds->Max(), closest))
                    {
                        continue;
                    }
                }
                for (size_t index = submesh.indexOffset; index + 2 < end; index += 3)
                {
                    if (indices[index] >= vertices.size() || indices[index + 1] >= vertices.size() || indices[index + 2] >= vertices.size())
                    {
                        continue;
                    }
                    const auto& first = vertices[indices[index]];
                    const auto& second = vertices[indices[index + 1]];
                    const auto& third = vertices[indices[index + 2]];
                    const auto hit = IntersectTriangle(local, VertexPosition(first, palette), VertexPosition(second, palette),
                        VertexPosition(third, palette), twoSided || ground != entt::null, mirrored, closest);
                    if (!hit)
                    {
                        continue;
                    }
                    const glm::vec2 uv = first.TexC * (1.0f - hit->barycentric.x - hit->barycentric.y) +
                        second.TexC * hit->barycentric.x + third.TexC * hit->barycentric.y;
                    if (!MaterialVisible(material, resources, uv))
                    {
                        continue;
                    }
                    if (hit->distance < closest || hovered == entt::null || entt::to_integral(entity) < entt::to_integral(hovered))
                    {
                        closest = hit->distance;
                        hovered = entity;
                    }
                }
            }
        }
        return hovered;
    }

    inline entt::entity PickTerrain(entt::registry& registry, const TerrainSystem& terrain, const Ray& ray,
        float& closest)
    {
        entt::entity hovered = entt::null;
        for (const auto entity : registry.view<TerrainComponent, TransformComponent>())
        {
            const auto resource = terrain.GetResource(entity);
            const auto& transform = registry.get<TransformComponent>(entity);
            if (!resource || resource->grids.empty() || !Terrain::ValidTransform(transform))
            {
                continue;
            }
            const Ray local{(ray.origin - transform.position) / transform.scale,
                ray.direction / transform.scale, ray.nearDistance, ray.farDistance};
            for (const auto& chunk : resource->chunks)
            {
                if (!IntersectsBounds(local, chunk.min, chunk.max, closest))
                {
                    continue;
                }
                // Match the heightfield renderer's grid and skirts, selecting LOD for this camera.
                const glm::vec3 minimum = transform.position + chunk.min * transform.scale;
                const glm::vec3 maximum = transform.position + chunk.max * transform.scale;
                glm::vec3 delta = glm::max(glm::max(minimum - ray.origin, ray.origin - maximum), glm::vec3(0.0f));
                delta.y = 0.0f;
                const auto lod = Terrain::SelectLod(glm::length(delta), 0, resource->settings);
                const auto& grid = resource->grids[(std::min)(size_t(lod), resource->grids.size() - 1)];
                const auto point = [&](uint32_t index)
                {
                    const auto& vertex = grid.vertices[index];
                    const auto sampleX = chunk.x + (std::min)(static_cast<uint32_t>(vertex.x), chunk.cellsX);
                    const auto sampleZ = chunk.z + (std::min)(static_cast<uint32_t>(vertex.z), chunk.cellsZ);
                    glm::vec3 result = resource->Point(sampleX, sampleZ);
                    result.y -= vertex.y * chunk.skirt;
                    return result;
                };
                for (size_t index = 0; index + 2 < grid.indices.size(); index += 3)
                {
                    const auto hit = IntersectTriangle(local, point(grid.indices[index]), point(grid.indices[index + 1]),
                        point(grid.indices[index + 2]), true, false, closest);
                    if (hit && (hit->distance < closest || hovered == entt::null ||
                        entt::to_integral(entity) < entt::to_integral(hovered)))
                    {
                        closest = hit->distance;
                        hovered = entity;
                    }
                }
            }
        }
        return hovered;
    }
}
