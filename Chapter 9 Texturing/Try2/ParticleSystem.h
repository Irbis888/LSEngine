#pragma once

#include "Commons.h"
#include <memory>
#include <random>
#include <string>
#include <unordered_map>
#include <vector>

class ResourceManager;

using ParticleHandle = uint64_t;

struct ParticleEmitterComponent
{
    std::string effect;
    glm::vec3 offset{0.0f};
    float scale = 1.0f;
    bool enabled = true;
    bool autoplay = true;

    ParticleHandle handle = 0;
    bool observed = false;
    bool stopped = false;
    std::string activeEffect;
    std::string error;
};

struct ParticleEmitterDefinition
{
    MaterialID material = 0;
    glm::vec3 offset{0.0f};
    glm::vec3 positionSpread{0.0f};
    glm::vec3 velocity{0.0f};
    glm::vec3 velocitySpread{0.0f};
    glm::vec3 acceleration{0.0f};
    glm::vec4 startColor{1.0f};
    glm::vec4 endColor{1.0f, 1.0f, 1.0f, 0.0f};
    glm::vec2 lifetime{1.0f};
    glm::vec2 size{1.0f};
    glm::uvec2 atlas{1};
    float rate = 0.0f;
    float duration = 0.0f;
    uint32_t burst = 0;
    uint32_t limit = 128;
    bool local = false;
};

struct ParticleEffect
{
    static constexpr std::string_view ResourceType = "ParticleEffect";
    std::string name;
    std::vector<ParticleEmitterDefinition> emitters;
};

struct ParticleSprite
{
    glm::vec3 position;
    glm::vec4 color;
    glm::vec2 uvOrigin;
    glm::vec2 uvSize;
    float size;
    MaterialID material;
};

class ParticleSystem
{
public:
    static constexpr uint32_t MaxParticles = 4096;
    static constexpr uint32_t MaxEmitters = 512;

    struct Statistics
    {
        size_t activeEmitters = 0;
        size_t liveParticles = 0;
    };

    explicit ParticleSystem(ResourceManager& resources) : mResources(resources) {}

    ParticleHandle PlayAt(const std::string& effect, glm::vec3 position, float scale = 1.0f);
    ParticleHandle PlayAttached(entt::registry& registry, const std::string& effect, entt::entity owner,
        glm::vec3 offset = {}, float scale = 1.0f, const std::string& socket = {});
    bool Move(ParticleHandle handle, glm::vec3 position);
    bool Stop(ParticleHandle handle);
    void PlayComponent(entt::registry& registry, entt::entity owner, bool restart);
    void StopComponent(ParticleEmitterComponent& component);
    void Update(entt::registry& registry, float seconds);
    void Reset();
    const Statistics& GetStatistics() const { return mStatistics; }
    std::span<const ParticleSprite> Sprites() const { return mSprites; }

private:
    struct Particle
    {
        glm::vec3 position;
        glm::vec3 velocity;
        glm::vec3 acceleration;
        float age;
        float lifetime;
        float scale;
    };

    struct Emitter
    {
        std::vector<Particle> particles;
        float remainder = 0.0f;
        bool firstUpdate = true;
    };

    struct Instance
    {
        std::shared_ptr<const ParticleEffect> effect;
        std::vector<Emitter> emitters;
        entt::entity owner = entt::null;
        std::string socket;
        glm::mat4 basis{1.0f};
        glm::vec3 offset{0.0f};
        float scale = 1.0f;
        float age = 0.0f;
        bool emitting = true;
        bool componentOwned = false;
    };

    ParticleHandle Start(const std::string& effect, Instance instance);
    bool UpdateBasis(entt::registry& registry, Instance& instance) const;
    void Simulate(Instance& instance, float seconds, size_t& budget);
    void BuildSprites(const Instance& instance);
    glm::vec3 RandomSpread(glm::vec3 spread);

    ResourceManager& mResources;
    std::unordered_map<ParticleHandle, Instance> mInstances;
    std::vector<ParticleSprite> mSprites;
    std::mt19937 mRandom{2783351};
    ParticleHandle mNextHandle = 1;
    Statistics mStatistics;
};
