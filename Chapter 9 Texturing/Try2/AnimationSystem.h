#pragma once

#include "Animation.h"
#include "Commons.h"

class ResourceManager;
class JobSystem;

class AnimationSystem
{
public:
    AnimationSystem(ResourceManager& resources, JobSystem& jobs);
    void Update(entt::registry& registry, float deltaTime, bool gameMode);

private:
    struct Evaluation
    {
        AnimationComponent* component;
        const SkeletalAnimation* skeleton;
    };

    ResourceManager& mResources;
    JobSystem& mJobs;
    std::vector<Evaluation> mEvaluations;
};

