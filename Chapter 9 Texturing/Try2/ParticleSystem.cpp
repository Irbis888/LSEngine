#include "ParticleSystem.h"
#include "ResourceManager.h"
#include "d3dUtils.h"

#include <glm/gtc/matrix_transform.hpp>
#include <algorithm>
#include <cmath>
#include <iostream>
#include <stdexcept>

namespace
{
    bool Finite(glm::vec3 value)
    {
        return std::isfinite(value.x) && std::isfinite(value.y) && std::isfinite(value.z);
    }
}

ParticleHandle ParticleSystem::Start(const std::string& effect, Instance instance)
{
    if (!Finite(instance.offset) || !std::isfinite(instance.scale) ||
        instance.scale <= 0.0f || instance.scale > 100.0f)
    {
        throw std::invalid_argument("VuoksaSystem " + effect + ": invalid emitter offset or scale");
    }
    instance.effect = mResources.LoadParticleEffect(effect);
    size_t emitterCount = instance.effect->emitters.size();
    for (const auto& entry : mInstances)
    {
        emitterCount += entry.second.emitters.size();
    }
    if (emitterCount > MaxEmitters)
    {
        return 0;
    }
    instance.emitters.resize(instance.effect->emitters.size());
    const ParticleHandle handle = mNextHandle++;
    mInstances.emplace(handle, std::move(instance));
    return handle;
}

ParticleHandle ParticleSystem::PlayAt(const std::string& effect, glm::vec3 position, float scale)
{
    Instance instance;
    instance.offset = position;
    instance.basis[3] = glm::vec4(position, 1.0f);
    instance.scale = scale;
    return Start(effect, std::move(instance));
}

ParticleHandle ParticleSystem::PlayAttached(entt::registry& registry, const std::string& effect,
    entt::entity owner, glm::vec3 offset, float scale, const std::string& socket)
{
    Instance instance;
    instance.owner = owner;
    instance.offset = offset;
    instance.scale = scale;
    instance.socket = socket;
    if (owner == entt::null || !UpdateBasis(registry, instance))
    {
        throw std::invalid_argument("VuoksaSystem " + effect + ": invalid owner or socket '" + socket + "'");
    }
    return Start(effect, std::move(instance));
}

bool ParticleSystem::Move(ParticleHandle handle, glm::vec3 position)
{
    const auto found = mInstances.find(handle);
    if (found == mInstances.end() || found->second.owner != entt::null || !Finite(position))
    {
        return false;
    }
    found->second.offset = position;
    found->second.basis[3] = glm::vec4(position, 1.0f);
    return true;
}

bool ParticleSystem::Stop(ParticleHandle handle)
{
    const auto found = mInstances.find(handle);
    if (found == mInstances.end())
    {
        return false;
    }
    found->second.emitting = false;
    return true;
}

void ParticleSystem::PlayComponent(entt::registry& registry, entt::entity owner, bool restart)
{
    auto& component = registry.get<ParticleEmitterComponent>(owner);
    if (component.handle && mInstances.contains(component.handle))
    {
        if (!restart && !component.stopped && mInstances.at(component.handle).emitting)
        {
            return;
        }
        if (restart)
        {
            mInstances.erase(component.handle);
        }
        else
        {
            Stop(component.handle);
        }
    }
    component.handle = 0;
    component.observed = true;
    component.stopped = false;
    component.activeEffect = component.effect;
    component.error.clear();
    if (!component.enabled || component.effect.empty())
    {
        return;
    }
    try
    {
        component.handle = PlayAttached(registry, component.effect, owner, component.offset, component.scale);
        if (component.handle)
        {
            mInstances.at(component.handle).componentOwned = true;
        }
        else
        {
            component.error = "VuoksaSystem " + component.effect + ": emitter limit reached";
        }
    }
    catch (const std::exception& error)
    {
        component.error = error.what();
    }
    if (!component.error.empty())
    {
        std::cerr << component.error << '\n';
    }
}

void ParticleSystem::StopComponent(ParticleEmitterComponent& component)
{
    Stop(component.handle);
    component.stopped = true;
}

bool ParticleSystem::UpdateBasis(entt::registry& registry, Instance& instance) const
{
    if (instance.owner == entt::null)
    {
        return true;
    }
    if (!registry.valid(instance.owner))
    {
        return false;
    }
    const auto* transform = registry.try_get<TransformComponent>(instance.owner);
    if (!transform)
    {
        return false;
    }
    instance.basis = d3dUtils::TransformComponentToGlmWorldMatrix(*transform);
    if (!instance.socket.empty())
    {
        const auto* mesh = registry.try_get<MeshComponent>(instance.owner);
        if (!mesh || !mesh->meshID)
        {
            return false;
        }
        const auto& skeleton = mResources.GetMesh(mesh->meshID).animation;
        if (!skeleton)
        {
            return false;
        }
        const auto node = std::find_if(skeleton->nodes.begin(), skeleton->nodes.end(),
            [&instance](const SkeletonNode& candidate) { return candidate.name == instance.socket; });
        if (node == skeleton->nodes.end())
        {
            return false;
        }
        const auto index = static_cast<size_t>(node - skeleton->nodes.begin());
        const auto* animation = registry.try_get<AnimationComponent>(instance.owner);
        if (animation && animation->poseMesh == mesh->meshID && index < animation->globals.size())
        {
            instance.basis *= animation->globals[index];
        }
        else
        {
            glm::mat4 rest = node->restLocal;
            for (auto parent = node->parent; parent != SkeletonNode::NoParent; parent = skeleton->nodes[parent].parent)
            {
                rest = skeleton->nodes[parent].restLocal * rest;
            }
            instance.basis *= rest;
        }
    }
    instance.basis = glm::translate(instance.basis, instance.offset);
    return true;
}

glm::vec3 ParticleSystem::RandomSpread(glm::vec3 spread)
{
    std::uniform_real_distribution<float> distribution(-1.0f, 1.0f);
    const float horizontal = distribution(mRandom);
    const float vertical = distribution(mRandom);
    const float forward = distribution(mRandom);
    return glm::vec3(horizontal, vertical, forward) * spread;
}

void ParticleSystem::Simulate(Instance& instance, float seconds, size_t& budget)
{
    bool emitting = false;
    for (size_t index = 0; index < instance.emitters.size(); ++index)
    {
        auto& emitter = instance.emitters[index];
        const auto& definition = instance.effect->emitters[index];
        const size_t previous = emitter.particles.size();
        for (auto& particle : emitter.particles)
        {
            particle.position += particle.velocity * seconds + particle.acceleration * (0.5f * seconds * seconds);
            particle.velocity += particle.acceleration * seconds;
            particle.age += seconds;
        }
        std::erase_if(emitter.particles, [](const Particle& particle)
        {
            return particle.age >= particle.lifetime;
        });
        budget += previous - emitter.particles.size();

        uint32_t spawnCount = 0;
        bool emitterRunning = false;
        if (instance.emitting && emitter.firstUpdate)
        {
            spawnCount = definition.burst;
        }
        emitter.firstUpdate = false;
        if (instance.emitting && definition.rate > 0.0f)
        {
            const float emitSeconds = definition.duration > 0.0f
                ? std::clamp(definition.duration - instance.age, 0.0f, seconds) : seconds;
            const float accrued = emitter.remainder + definition.rate * emitSeconds;
            const auto whole = static_cast<uint32_t>(accrued);
            emitter.remainder = accrued - static_cast<float>(whole);
            spawnCount += whole;
            if (definition.duration == 0.0f || instance.age + seconds < definition.duration)
            {
                emitterRunning = true;
                emitting = true;
            }
        }
        spawnCount = static_cast<uint32_t>(std::min({size_t(spawnCount), budget,
            size_t(definition.limit) - emitter.particles.size()}));
        budget -= spawnCount;
        std::uniform_real_distribution<float> lifetime(definition.lifetime.x, definition.lifetime.y);
        for (uint32_t count = 0; count < spawnCount; ++count)
        {
            const glm::vec3 point = (definition.offset + RandomSpread(definition.positionSpread)) * instance.scale;
            const glm::vec3 velocity = (definition.velocity + RandomSpread(definition.velocitySpread)) * instance.scale;
            const glm::vec3 acceleration = definition.acceleration * instance.scale;
            Particle particle{point, velocity, acceleration, 0.0f, lifetime(mRandom), instance.scale};
            if (!definition.local)
            {
                particle.position = glm::vec3(instance.basis * glm::vec4(point, 1.0f));
                particle.velocity = glm::mat3(instance.basis) * velocity;
                particle.acceleration = glm::mat3(instance.basis) * acceleration;
            }
            emitter.particles.push_back(particle);
        }
        if (emitterRunning || !emitter.particles.empty())
        {
            ++mStatistics.activeEmitters;
        }
    }
    instance.emitting = emitting;
    instance.age += seconds;
}

void ParticleSystem::BuildSprites(const Instance& instance)
{
    for (size_t index = 0; index < instance.emitters.size(); ++index)
    {
        const auto& definition = instance.effect->emitters[index];
        for (const auto& particle : instance.emitters[index].particles)
        {
            const float age = particle.age / particle.lifetime;
            const glm::vec2 granularity = 1.0f / glm::vec2(definition.atlas);
            const uint32_t frameCount = definition.atlas.x * definition.atlas.y;
            const uint32_t frame = std::min(static_cast<uint32_t>(age * frameCount), frameCount - 1);
            const glm::vec3 position = definition.local
                ? glm::vec3(instance.basis * glm::vec4(particle.position, 1.0f)) : particle.position;
            mSprites.push_back({position, glm::mix(definition.startColor, definition.endColor, age),
                glm::vec2(frame % definition.atlas.x, frame / definition.atlas.x) * granularity,
                granularity, glm::mix(definition.size.x, definition.size.y, age) * particle.scale,
                definition.material});
        }
    }
}

void ParticleSystem::Update(entt::registry& registry, float seconds)
{
    for (const auto owner : registry.view<ParticleEmitterComponent>())
    {
        auto& component = registry.get<ParticleEmitterComponent>(owner);
        if (component.activeEffect != component.effect || !component.enabled)
        {
            Stop(component.handle);
            component.observed = false;
            component.activeEffect = component.effect;
            component.error.clear();
        }
        if (component.enabled && !component.observed)
        {
            component.observed = true;
            if (component.autoplay)
            {
                PlayComponent(registry, owner, true);
            }
        }
    }

    mStatistics = {};
    mSprites.clear();
    const float elapsed = std::isfinite(seconds) ? std::clamp(seconds, 0.0f, 0.25f) : 0.0f;
    size_t budget = MaxParticles;
    for (auto& [handle, instance] : mInstances)
    {
        for (const auto& emitter : instance.emitters)
        {
            budget -= emitter.particles.size();
        }
    }
    for (auto iterator = mInstances.begin(); iterator != mInstances.end();)
    {
        auto& instance = iterator->second;
        if (instance.componentOwned && registry.valid(instance.owner))
        {
            const auto* component = registry.try_get<ParticleEmitterComponent>(instance.owner);
            if (component && component->handle == iterator->first && std::isfinite(component->scale) &&
                component->scale > 0.0f && component->scale <= 100.0f && Finite(component->offset))
            {
                instance.offset = component->offset;
                instance.scale = component->scale;
            }
        }
        if (!UpdateBasis(registry, instance) || (instance.componentOwned &&
            !registry.all_of<ParticleEmitterComponent>(instance.owner)))
        {
            for (const auto& emitter : instance.emitters)
            {
                budget += emitter.particles.size();
            }
            iterator = mInstances.erase(iterator);
            continue;
        }
        const size_t before = mSprites.size();
        Simulate(instance, elapsed, budget);
        BuildSprites(instance);
        if (!instance.emitting && mSprites.size() == before)
        {
            iterator = mInstances.erase(iterator);
        }
        else
        {
            ++iterator;
        }
    }
    mStatistics.liveParticles = mSprites.size();
}

void ParticleSystem::Reset()
{
    mInstances.clear();
    mSprites.clear();
    mStatistics = {};
}
