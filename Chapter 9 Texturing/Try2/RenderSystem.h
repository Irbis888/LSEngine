#pragma once
#include "Commons.h"
#include "ResourceManager.h"
#include "World.h"
#include "TerrainSystem.h"
#include "ParticleSystem.h"
#include "d3dUtils.h"
#if defined(LSENGINE_WITH_NAVIGATION)
#include "Navigation/NavigationSystem.h"
#endif
#include <glm/gtc/matrix_transform.hpp>
#include <algorithm>
#include <array>
#include <cmath>

namespace Navigation
{
    class NavigationSystem;
}

class RenderSystem : public ISystem
{
public:
    RenderSystem(IRenderAdapter* adapter, ResourceManager& resources, TerrainSystem* terrain = nullptr,
        const ParticleSystem* particles = nullptr
#if defined(LSENGINE_WITH_NAVIGATION)
        , Navigation::NavigationSystem* navigation = nullptr
#endif
    )
        : mAdapter(adapter), mTerrain(terrain), mResources(resources), mParticles(particles)
#if defined(LSENGINE_WITH_NAVIGATION)
        , mNavigation(navigation)
#endif
    {
    }
    void Update(entt::registry& reg, const FrameContext& context) override
    {
        mAdapter->SetTimeData(context.timer.TotalTime(), context.timer.DeltaTime());
        glm::vec3 eyePosition(0);
        glm::vec3 viewDirection(0, 0, 1);
        glm::mat4 cameraBasis(1.0f);
        for (auto entity : reg.view<TransformComponent, CameraComponent>())
        {
            const auto& transform = reg.get<TransformComponent>(entity);
            eyePosition = transform.position;
            // The camera applies roll, then pitch, then yaw; roll leaves forward unchanged.
            viewDirection = glm::vec3(
                std::cos(transform.rotation.x) * std::sin(transform.rotation.y),
                -std::sin(transform.rotation.x),
                std::cos(transform.rotation.x) * std::cos(transform.rotation.y));
            const glm::mat4 identity(1.0f);
            cameraBasis = glm::rotate(identity, transform.rotation.y, glm::vec3(0, 1, 0)) *
                glm::rotate(identity, transform.rotation.x, glm::vec3(1, 0, 0)) *
                glm::rotate(identity, transform.rotation.z, glm::vec3(0, 0, 1));
            mAdapter->SetCamera(reg.get<CameraComponent>(entity), transform);
            break;
        }
        SceneLightData lights;
        glm::vec3 ambient(0.0f);
        bool hasAmbient = false;
        reg.view<AmbientLightComponent>().each([&](const AmbientLightComponent& component)
        {
            hasAmbient = true;
            if (component.enabled)
            {
                ambient += component.color * component.intensity;
            }
        });
        if (hasAmbient)
        {
            lights.ambient = glm::vec4(ambient, 1.0f);
        }
        reg.view<TransformComponent, DirectionalLightComponent>().each([&lights](const TransformComponent& transform, const DirectionalLightComponent& light)
            {
                if (!light.enabled || lights.directionalLights.size() >= RenderDirectionalLightCount)
                {
                    return;
                }

                const glm::vec3 direction = LightDirectionFromRotation(transform.rotation);
                lights.directionalLights.push_back(DirectionalLightData{
                    light.color * light.intensity,
                    direction });
            });
        reg.view<TransformComponent, PointLightComponent>().each([&lights](const TransformComponent& transform, const PointLightComponent& light)
            {
                if (!light.enabled || lights.pointLights.size() >= RenderPointLightCount)
                {
                    return;
                }

                lights.pointLights.push_back(PointLightData{
                    light.color * light.intensity,
                    transform.position,
                    light.falloffStart,
                    light.falloffEnd });
            });
        reg.view<TransformComponent, SpotLightComponent>().each([&lights](const TransformComponent& transform, const SpotLightComponent& light)
            {
                if (!light.enabled || lights.spotLights.size() >= RenderSpotLightCount)
                {
                    return;
                }

                lights.spotLights.push_back(SpotLightData{
                    light.color * light.intensity,
                    transform.position,
                    LightDirectionFromRotation(transform.rotation),
                    light.falloffStart,
                    light.falloffEnd,
                    light.spotPower });
            });
        CollectEmissiveLights(reg, eyePosition, lights);
        mAdapter->SetLights(lights);
		mAdapter->UpdCB();
        SubmitMeshes(reg, eyePosition, viewDirection, cameraBasis);
#if defined(LSENGINE_WITH_NAVIGATION)
        if (mNavigation)
        {
            GpuRegion navigationRegion(*mAdapter, "Navigation debug");
            mNavigation->DrawDebug(reg, *mAdapter);
        }
#endif
    }
private:
    IRenderAdapter* mAdapter;
    TerrainSystem* mTerrain;
    ResourceManager& mResources;
    const ParticleSystem* mParticles;
#if defined(LSENGINE_WITH_NAVIGATION)
    Navigation::NavigationSystem* mNavigation = nullptr;
#endif

    struct Submission
    {
        entt::entity entity;
        const TransformComponent* transform;
        MeshID mesh;
        uint32_t submesh;
        MaterialID material;
        std::span<const SkinMatrix> palette;
        float depth;
        int layer;
        bool blended;
    };
    std::vector<Submission> mSubmissions;
    std::vector<std::pair<float, const ParticleSprite*>> mSortedSprites;
    std::vector<Vertex> mParticleVertices;

    void SubmitMeshes(entt::registry& registry, const glm::vec3& eyePosition, const glm::vec3& viewDirection,
        const glm::mat4& cameraBasis)
    {
        CollectSubmissions(registry, eyePosition, viewDirection);
        ZoneScopedN("Render submit (bind material + draw)");
        // Submissions are sorted opaque/masked first, then blended back to front.
        const auto firstBlended = std::find_if(mSubmissions.begin(), mSubmissions.end(), [](const Submission& submission)
        {
            return submission.blended;
        });
        {
            GpuRegion opaqueRegion(*mAdapter, "Opaque and masked");
            DrawSubmissions(mSubmissions.begin(), firstBlended);
        }
        if (mTerrain)
        {
            GpuRegion terrainRegion(*mAdapter, "Terrain");
            mTerrain->Draw(registry);
        }
        GpuRegion transparentRegion(*mAdapter, "Transparent (back to front)");
        SubmitTransparent(firstBlended, eyePosition, viewDirection, cameraBasis);
    }

    void SubmitTransparent(std::vector<Submission>::const_iterator mesh,
        glm::vec3 eyePosition, glm::vec3 direction, const glm::mat4& basis)
    {
        mSortedSprites.clear();
        if (mParticles)
        {
            for (const auto& sprite : mParticles->Sprites())
            {
                const float depth = glm::dot(sprite.position - eyePosition, direction);
                if (depth + sprite.size > 0.0f)
                {
                    mSortedSprites.emplace_back(depth, &sprite);
                }
            }
        }
        std::stable_sort(mSortedSprites.begin(), mSortedSprites.end(), [](const auto& left, const auto& right)
        {
            return left.first > right.first;
        });

        const glm::vec3 right(basis[0]);
        const glm::vec3 up(basis[1]);
        auto sprite = mSortedSprites.cbegin();
        while (mesh != mSubmissions.cend() || sprite != mSortedSprites.cend())
        {
            const auto drawMesh = [&]()
            {
                return mesh != mSubmissions.cend() && (sprite == mSortedSprites.cend() ||
                    mesh->layer < 0 || (mesh->layer == 0 && mesh->depth >= sprite->first));
            };
            if (drawMesh())
            {
                const auto first = mesh++;
                while (drawMesh())
                {
                    ++mesh;
                }
                DrawSubmissions(first, mesh);
                continue;
            }

            const auto material = sprite->second->material;
            mParticleVertices.clear();
            do
            {
                AppendParticle(*sprite->second, right, up);
                ++sprite;
            }
            while (sprite != mSortedSprites.cend() && sprite->second->material == material && !drawMesh());
            mAdapter->DrawParticleBatch(mParticleVertices, material);
        }
    }

    void AppendParticle(const ParticleSprite& sprite, glm::vec3 right, glm::vec3 up)
    {
        constexpr std::array<glm::vec2, 6> corners{{
            {0, 1}, {0, 0}, {1, 0}, {0, 1}, {1, 0}, {1, 1}
        }};
        for (const auto corner : corners)
        {
            const glm::vec3 offset = (right * (corner.x - 0.5f) + up * (0.5f - corner.y)) * sprite.size;
            // The dedicated particle shader reads vertex color from the unused tangent and skin-weight slots.
            const glm::vec2 inset = sprite.uvSize / 128.0f;
            Vertex vertex(sprite.position + offset, glm::vec3(0), glm::vec3(sprite.color),
                sprite.uvOrigin + inset + corner * (sprite.uvSize - 2.0f * inset));
            vertex.JointWeights.w = sprite.color.a;
            mParticleVertices.push_back(vertex);
        }
    }

    void DrawSubmissions(std::vector<Submission>::const_iterator begin, std::vector<Submission>::const_iterator end)
    {
        for (auto submission = begin; submission != end; ++submission)
        {
            mAdapter->SetRenderEntity(submission->entity);
            mAdapter->SetTransform(*submission->transform);
            mAdapter->SetSkinPalette(submission->palette);
            mAdapter->DrawSubmeshWithMaterial(submission->mesh, submission->submesh, submission->material);
        }
        mAdapter->SetSkinPalette({});
    }

    void CollectSubmissions(entt::registry& registry, const glm::vec3& eyePosition, const glm::vec3& viewDirection)
    {
        ZoneScopedN("Render collect and sort");
        mSubmissions.clear();
        for (auto entity : registry.view<TransformComponent, MeshComponent>())
        {
            const auto& transform = registry.get<TransformComponent>(entity);
            const auto& meshComponent = registry.get<MeshComponent>(entity);
            const MeshID meshID = meshComponent.meshID;
            if (!meshID)
            {
                continue;
            }
            const auto& mesh = mResources.GetMesh(meshID);
            std::span<const SkinMatrix> palette;
            if (mesh.animation)
            {
                const auto* player = registry.try_get<AnimationComponent>(entity);
                palette = player && player->poseMesh == meshID && !player->palette.empty()
                    ? std::span<const SkinMatrix>(player->palette)
                    : std::span<const SkinMatrix>(mesh.animation->bindPalette);
            }
            const auto* overrideMaterial = registry.try_get<MaterialComponent>(entity);
            const auto* order = registry.try_get<RenderOrderComponent>(entity);
            const glm::mat4 worldMatrix = d3dUtils::TransformComponentToGlmWorldMatrix(transform);
            for (uint32_t index = 0; index < mesh.submeshes.size(); ++index)
            {
                const MaterialID materialID = overrideMaterial && overrideMaterial->material
                    ? overrideMaterial->material : (meshComponent.inlineMaterial
                        ? meshComponent.inlineMaterial : mesh.submeshes[index].material);
                const auto& material = mResources.GetMaterial(materialID);
                const bool blended = material.base && material.base->renderState.blendEnabled;
                const glm::vec3 center = blended
                    ? glm::vec3(worldMatrix * glm::vec4(mesh.submeshes[index].center, 1.0f))
                    : transform.position;
                const float depth = glm::dot(center - eyePosition, viewDirection);
                mSubmissions.push_back({entity, &transform, meshID, index, materialID, palette,
                    std::isfinite(depth) ? depth : 0.0f, order ? order->layer : 0, blended});
            }
        }
        std::sort(mSubmissions.begin(), mSubmissions.end(), [](const Submission& left, const Submission& right)
        {
            if (left.blended != right.blended)
            {
                return !left.blended;
            }
            if (left.layer != right.layer)
            {
                return left.layer < right.layer;
            }
            if (left.depth != right.depth)
            {
                return left.blended ? left.depth > right.depth : left.depth < right.depth;
            }
            if (left.entity != right.entity)
            {
                return entt::to_integral(left.entity) < entt::to_integral(right.entity);
            }
            return left.submesh < right.submesh;
        });
    }

    void CollectEmissiveLights(entt::registry& registry, const glm::vec3& eyePosition, SceneLightData& lights)
    {
        struct Candidate
        {
            float distance;
            PointLightData light;
        };
        std::array<Candidate, RenderEmissiveLightCount> nearest{};
        size_t count = 0;
        for (auto entity : registry.view<TransformComponent, MeshComponent>())
        {
            const auto& meshComponent = registry.get<MeshComponent>(entity);
            if (!meshComponent.meshID)
            {
                continue;
            }
            const auto& mesh = mResources.GetMesh(meshComponent.meshID);
            if ((mesh.state != ResourceState::Ready && !mesh.isPrimitive) || mesh.submeshes.empty())
            {
                continue;
            }

            const glm::vec3 position = registry.get<TransformComponent>(entity).position;
            PointLightData strongest;
            float peak = 0;
            const auto consider = [&](MaterialID material)
            {
                const auto& parameters = mResources.GetMaterial(material).parameters;
                if (!std::isfinite(parameters.emissiveLightRange) || parameters.emissiveLightRange <= 0 ||
                    !std::isfinite(parameters.emissiveIntensity) || parameters.emissiveIntensity <= 0)
                {
                    return;
                }
                const glm::vec3 color = glm::clamp(parameters.emissiveColor, 0.0f, 1.0f);
                const glm::vec3 strength = color * std::min(parameters.emissiveIntensity, 100.0f);
                const float brightness = std::max({strength.r, strength.g, strength.b});
                if (std::isfinite(brightness) && brightness > peak)
                {
                    peak = brightness;
                    strongest = {strength, position, 0, std::min(parameters.emissiveLightRange, 1000.0f)};
                }
            };
            if (const auto* component = registry.try_get<MaterialComponent>(entity); component && component->material)
            {
                consider(component->material);
            }
            else if (meshComponent.inlineMaterial)
            {
                consider(meshComponent.inlineMaterial);
            }
            else
            {
                for (const auto& submesh : mesh.submeshes)
                {
                    consider(submesh.material);
                }
            }
            if (peak <= 0)
            {
                continue;
            }
            const float distance = glm::distance(eyePosition, position) - strongest.falloffEnd;
            if (!std::isfinite(distance))
            {
                continue;
            }
            size_t index = 0;
            while (index < count && nearest[index].distance <= distance)
            {
                ++index;
            }
            if (index == nearest.size())
            {
                continue;
            }
            count = std::min(count + 1, nearest.size());
            for (size_t next = count - 1; next > index; --next)
            {
                nearest[next] = nearest[next - 1];
            }
            nearest[index] = {distance, strongest};
        }
        for (size_t index = 0; index < count; ++index)
        {
            lights.emissiveLights.push_back(nearest[index].light);
        }
    }
};

