#include "AnimationDemoController.h"
#include "Animation.h"
#include "ScriptComponent.h"
#include <algorithm>
#include <cmath>

namespace
{
    constexpr float OrbitRadius = 1.45f;
}

entt::entity AnimationDemoController::ControlledEntity(entt::registry& registry) const
{
    auto view = registry.view<AnimationComponent, TransformComponent>();
    for (const auto entity : view)
    {
        if (view.get<AnimationComponent>(entity).settings.demoController)
        {
            return entity;
        }
    }
    return entt::null;
}

void AnimationDemoController::StopSimulation(entt::registry& registry, uint64_t generation)
{
    if (simulate && mGeneration == generation && registry.valid(mEntity))
    {
        if (auto* transform = registry.try_get<TransformComponent>(mEntity))
        {
            *transform = mOriginal;
        }
    }
    simulate = false;
    orbit = false;
    overrideParameters = false;
    mEntity = entt::null;
    mOrbitStarted = false;
    mStance = 0;
}

void AnimationDemoController::Update(entt::registry& registry, uint64_t generation,
    const InputState& input, float seconds, bool gameMode, bool typing)
{
    if (mGeneration != generation)
    {
        mGeneration = generation;
        mEntity = entt::null;
        mOrbitStarted = false;
        mStance = 0;
    }
    if (!simulate && !gameMode)
    {
        return;
    }
    const auto entity = ControlledEntity(registry);
    if (entity == entt::null)
    {
        return;
    }
    auto& transform = registry.get<TransformComponent>(entity);
    if (mEntity != entity)
    {
        mEntity = entity;
        mOriginal = transform;
        mStance = 0;
    }
    if (const auto* script = registry.try_get<ScriptComponent>(entity); script && script->enabled)
    {
        return;
    }
    auto& animation = registry.get<AnimationComponent>(entity);
    if (overrideParameters || !animation.graph.asset)
    {
        return;
    }
    if (!typing)
    {
        if (input.keysPressed['1'])
        {
            mStance = 0;
        }
        if (input.keysPressed['2'])
        {
            mStance = 1;
        }
        if (input.keysPressed['3'])
        {
            mStance = 2;
        }
        if (input.keysPressed['O'])
        {
            orbit = !orbit;
        }
        if (input.keysPressed[VK_SPACE])
        {
            animation.Trigger("Attack");
        }
    }
    const bool running = mStance == 0 && !typing && input.keys[VK_SHIFT];
    const float speed = mStance == 2 ? 0.38f : (mStance == 1 ? 0.62f : (running ? 2.0f : 1.05f));
    const auto originalPosition = transform.position;
    if (orbit && !mOrbitStarted)
    {
        mCenter = transform.position + glm::vec3(OrbitRadius, 0.0f, 0.0f);
        mAngle = glm::pi<float>();
        mOrbitTime = 0.0f;
    }
    mOrbitStarted = orbit;
    if (orbit)
    {
        mOrbitTime += seconds;
        const float orbitSpeed = speed * (0.78f + 0.22f * std::cos(mOrbitTime * 1.8f));
        mAngle += orbitSpeed * seconds / OrbitRadius;
        transform.position = mCenter + OrbitRadius * glm::vec3(std::cos(mAngle), 0.0f, std::sin(mAngle));
        const auto look = mCenter - transform.position;
        // The Zak rig faces -Z in engine space at zero yaw.
        transform.rotation.y = std::atan2(-look.x, -look.z);
    }
    else if (!typing)
    {
        const glm::vec2 axes{
            static_cast<float>(input.keys['D']) - static_cast<float>(input.keys['A']),
            static_cast<float>(input.keys['W']) - static_cast<float>(input.keys['S'])
        };
        const glm::vec2 movement = axes / (std::max)(1.0f, glm::length(axes));
        const float yaw = transform.rotation.y;
        const glm::vec3 forward{-std::sin(yaw), 0.0f, -std::cos(yaw)};
        const glm::vec3 right = glm::cross(glm::vec3(0, 1, 0), forward);
        transform.position += (forward * movement.y + right * movement.x) * speed * seconds;
        transform.position.x = glm::clamp(transform.position.x, -5.2f, 5.2f);
        transform.position.z = glm::clamp(transform.position.z, -5.2f, 5.2f);
    }
    const float yaw = transform.rotation.y;
    const glm::vec3 forward{-std::sin(yaw), 0.0f, -std::cos(yaw)};
    const glm::vec3 right = glm::cross(glm::vec3(0, 1, 0), forward);
    const auto velocity = seconds > 0.0f ? (transform.position - originalPosition) / seconds : glm::vec3(0.0f);
    animation.SetFloat("Forward", glm::dot(velocity, forward));
    animation.SetFloat("Lateral", glm::dot(velocity, right));
    animation.SetBool("Moving", glm::dot(velocity, velocity) > 0.0025f);
    animation.SetBool("Run", running);
    animation.SetInt("Stance", mStance);
}
