#pragma once

#include "Animation.h"
#include "Commons.h"
#include <unordered_map>

class ResourceManager;
class JobSystem;
void UpdateAnimationGraph(AnimationComponent& component, const SkeletalAnimation& skeleton, double elapsed);

class AnimationSystem
{
public:
    AnimationSystem(ResourceManager& resources, JobSystem& jobs);
    void Update(entt::registry& registry, float deltaTime, bool gameMode);
    std::shared_ptr<const AnimationStateMachine> LoadGraph(const std::string& reference);
    std::string SaveGraph(const std::string& reference, const AnimationStateMachine& graph);
    void ClearGraphCache()
    {
        mGraphs.clear();
    }

    struct Statistics
    {
        size_t active = 0;
        double milliseconds = 0.0;
    };

    const Statistics& GetStatistics() const
    {
        return mStatistics;
    }

private:
    struct Evaluation
    {
        AnimationComponent* component;
        const SkeletalAnimation* skeleton;
        bool compatible;
    };

    struct GraphResource
    {
        std::shared_ptr<const AnimationStateMachine> asset;
        std::string error;
        bool used = false;
    };

    GraphResource& ResolveGraph(const std::string& reference);

    ResourceManager& mResources;
    JobSystem& mJobs;
    std::vector<Evaluation> mEvaluations;
    std::unordered_map<std::string, GraphResource> mGraphs;
    Statistics mStatistics;
};

