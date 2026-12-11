#pragma once

#include "Commons.h"

class AnimationDemoController
{
public:
    bool simulate = false;
    bool orbit = false;
    bool overrideParameters = false;

    entt::entity ControlledEntity(entt::registry& registry) const;
    void Update(entt::registry& registry, uint64_t generation, const InputState& input,
        float seconds, bool gameMode, bool typing);
    void StopSimulation(entt::registry& registry, uint64_t generation);

private:
    uint64_t mGeneration = 0;
    entt::entity mEntity = entt::null;
    TransformComponent mOriginal{};
    glm::vec3 mCenter{0.0f};
    float mAngle = 0.0f;
    float mOrbitTime = 0.0f;
    bool mOrbitStarted = false;
    int mStance = 0;
};
