#pragma once

#include "Commons.h"
#include "NavigationDebugRenderer.h"
#include "NavigationGeometry.h"

#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>

class JobSystem;
class ResourceManager;

namespace Navigation
{
    class NavigationSystem : public ISystem
    {
    public:
        NavigationSystem(JobSystem& jobs, ResourceManager& resources, std::filesystem::path assetRoot);
        ~NavigationSystem() override;
        NavigationSystem(const NavigationSystem&) = delete;
        NavigationSystem& operator=(const NavigationSystem&) = delete;

        void Shutdown();
        void Reset();
        void OnSceneReady(entt::registry& registry, uint64_t sceneGeneration);
        void BeginPlay();
        void EndPlay();
        void Update(entt::registry& registry, const FrameContext& context) override;

        bool BeginBake(const entt::registry& registry, uint64_t sceneGeneration);
        bool BeginBake(std::shared_ptr<const NavigationGeometrySnapshot> snapshot,
            const NavMeshRegionComponent& settings, uint64_t sceneGeneration);
        void CancelBake();
        bool IsBakeActive() const;
        BakeProgress GetBakeProgress() const;

        bool SaveAsset(const std::filesystem::path& file, std::string& error) const;
        bool LoadAsset(const std::filesystem::path& file, std::string& error);
        bool HasNavMesh() const;
        const NavMeshRegionComponent* GetRegionSettings() const;
        const std::string& GetLastError() const;

        uint64_t SetDestination(entt::registry& registry, entt::entity entity, glm::vec3 destination);
        uint64_t RequestPath(entt::registry& registry, entt::entity entity);
        void Cancel(entt::entity entity);
        const PathResult* GetPath(entt::entity entity) const;
        const PathResult* GetPath(uint64_t requestId) const;
        PathResult FindPath(glm::vec3 start, glm::vec3 goal, const NavAgentComponent& agent) const;
        std::optional<glm::vec3> FindNearestPoint(glm::vec3 position, const NavAgentComponent& agent) const;
        RaycastResult Raycast(glm::vec3 start, glm::vec3 goal, const NavAgentComponent& agent) const;
        void SetQueryBudget(uint32_t maximumQueriesPerFrame);
        void DrawDebug(entt::registry& registry, IRenderAdapter& renderer);
        NavigationDebugOptions& GetDebugOptions();
        const NavigationDebugOptions& GetDebugOptions() const;

    private:
        struct Impl;
        std::unique_ptr<Impl> mImpl;
        bool mAutoBakePending = false;
        bool mAutoSavePending = false;
    };
}
