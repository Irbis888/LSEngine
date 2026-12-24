#include "NavigationSystem.h"

#include "AssetPaths.h"
#include "JobSystem.h"
#include "NavMeshAsset.h"
#include "RecastBuilder.h"
#include "ResourceManager.h"

#include <DetourNavMesh.h>
#include <DetourNavMeshBuilder.h>
#include <DetourNavMeshQuery.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cfloat>
#include <cstring>
#include <deque>
#include <limits>
#include <mutex>
#include <unordered_map>

namespace Navigation
{
    namespace
    {
        constexpr size_t MaximumConcurrentBakeJobs = 4;
        constexpr size_t MaximumPublishedTilesPerFrame = 4;

        dtNavMeshParams MakeDetourParameters(const NavigationMeshParameters& source)
        {
            dtNavMeshParams parameters{};
            std::copy(source.origin.begin(), source.origin.end(), parameters.orig);
            parameters.tileWidth = source.tileWidth;
            parameters.tileHeight = source.tileHeight;
            parameters.maxTiles = static_cast<int>(source.maxTiles);
            parameters.maxPolys = static_cast<int>(source.maxPolygons);
            return parameters;
        }

        std::unique_ptr<dtNavMesh> CreateNavMesh(const NavigationMeshParameters& parameters, dtStatus& status)
        {
            auto mesh = std::make_unique<dtNavMesh>();
            const dtNavMeshParams detourParameters = MakeDetourParameters(parameters);
            status = mesh->init(&detourParameters);
            if (dtStatusFailed(status))
            {
                return nullptr;
            }
            return mesh;
        }

        dtQueryFilter MakeFilter(const NavAgentComponent& agent)
        {
            dtQueryFilter filter;
            filter.setIncludeFlags(agent.allowedAreas);
            filter.setExcludeFlags(0);
            for (size_t index = 0; index < agent.areaCosts.size(); ++index)
            {
                filter.setAreaCost(static_cast<int>(index), agent.areaCosts[index]);
            }
            return filter;
        }

        float WrapAngle(float angle)
        {
            constexpr float pi = 3.14159265358979323846f;
            while (angle > pi)
            {
                angle -= 2.0f * pi;
            }
            while (angle < -pi)
            {
                angle += 2.0f * pi;
            }
            return angle;
        }
    }

    struct NavigationSystem::Impl
    {
        struct Request
        {
            uint64_t id = 0;
            uint64_t sceneGeneration = 0;
            entt::entity entity = entt::null;
            glm::vec3 start = glm::vec3(0.0f);
            NavAgentComponent agent;
        };

        struct FollowerState
        {
            uint64_t requestId = 0;
            uint64_t sceneGeneration = 0;
            size_t waypoint = 0;
            float speed = 0.0f;
        };

        struct BakeState
        {
            std::shared_ptr<const NavigationGeometrySnapshot> snapshot;
            NavMeshRegionComponent settings;
            NavigationMeshParameters meshParameters;
            uint64_t sceneGeneration = 0;
            TileGrid grid;
            size_t nextTile = 0;
            size_t totalTiles = 0;
            size_t receivedTiles = 0;
            size_t processedTiles = 0;
            std::atomic_bool cancellation{ false };
            bool failed = false;
            std::mutex resultMutex;
            std::vector<TileBuildResult> results;
            std::deque<TileBuildResult> ready;
            std::vector<JobSystem::TaskHandle> active;
            std::unique_ptr<dtNavMesh> staging;
            std::chrono::steady_clock::time_point started;
        };

        Impl(JobSystem& jobSystem, ResourceManager& resourceManager, std::filesystem::path root)
            : jobs(jobSystem), resources(resourceManager), assetRoot(std::move(root))
        {
        }

        JobSystem& jobs;
        ResourceManager& resources;
        std::filesystem::path assetRoot;
        std::unique_ptr<dtNavMesh> mesh;
        std::unique_ptr<dtNavMeshQuery> query;
        NavMeshRegionComponent settings;
        bool hasRegion = false;
        bool playing = false;
        bool shutdown = false;
        uint64_t sceneGeneration = 0;
        uint64_t geometryFingerprint = 0;
        uint64_t nextRequestId = 1;
        uint32_t queryBudget = 8;
        NavigationDebugOptions debugOptions;
        std::deque<Request> requests;
        std::unordered_map<uint64_t, PathResult> results;
        std::unordered_map<entt::entity, uint64_t> entityRequests;
        std::unordered_map<entt::entity, FollowerState> followers;
        std::shared_ptr<BakeState> bake;
        BakeProgress progress;
        std::string lastError;

        std::filesystem::path Resolve(const std::filesystem::path& file) const
        {
            return file.is_absolute() ? file : assetRoot / file;
        }

        std::optional<glm::vec3> FindNearestPoint(glm::vec3 position, const NavAgentComponent& agent) const
        {
            if (!query)
            {
                return std::nullopt;
            }
            const glm::vec3 recastPosition = EngineToRecast(position);
            const dtQueryFilter filter = MakeFilter(agent);
            dtPolyRef reference = 0;
            glm::vec3 nearest(0.0f);
            const dtStatus status = query->findNearestPoly(&recastPosition.x, &agent.searchExtents.x,
                &filter, &reference, &nearest.x);
            if (dtStatusFailed(status) || reference == 0)
            {
                return std::nullopt;
            }
            return RecastToEngine(nearest);
        }

        void CancelRequests()
        {
            for (auto& [id, result] : results)
            {
                if (result.status == PathStatus::Pending)
                {
                    result.status = PathStatus::Cancelled;
                }
            }
            requests.clear();
            followers.clear();
        }

        void WaitForBake()
        {
            if (!bake)
            {
                return;
            }
            bake->cancellation.store(true, std::memory_order_relaxed);
            for (auto& task : bake->active)
            {
                jobs.Wait(task);
            }
            bake->active.clear();
            bake.reset();
            progress.active = false;
        }

        void Reset()
        {
            WaitForBake();
            CancelRequests();
            query.reset();
            mesh.reset();
            results.clear();
            entityRequests.clear();
            hasRegion = false;
            geometryFingerprint = 0;
            settings = NavMeshRegionComponent{};
            lastError.clear();
            progress = BakeProgress{};
        }

        bool AddTile(dtNavMesh& destination, NavigationTileData& tile, std::string& error)
        {
            if (tile.data.empty() || tile.data.size() > static_cast<size_t>(std::numeric_limits<int>::max()))
            {
                error = "Navigation tile data size is invalid";
                return false;
            }
            const int dataSize = static_cast<int>(tile.data.size());
            auto* memory = static_cast<unsigned char*>(dtAlloc(dataSize, DT_ALLOC_PERM));
            if (!memory)
            {
                error = "Detour could not allocate tile data";
                return false;
            }
            std::memcpy(memory, tile.data.data(), tile.data.size());
            dtTileRef reference = 0;
            const dtStatus status = destination.addTile(memory, dataSize, DT_TILE_FREE_DATA, 0, &reference);
            if (dtStatusFailed(status) || reference == 0)
            {
                dtFree(memory);
                error = "Detour rejected navigation tile data";
                return false;
            }
            tile.reference = reference;
            return true;
        }

        bool InstallAsset(NavMeshAssetData asset, const NavMeshRegionComponent* expected, std::string& error)
        {
            if (expected && (asset.settings.revision != expected->revision ||
                asset.settings.assetPath != expected->assetPath))
            {
                error = "Navigation asset revision does not match the scene region";
                return false;
            }
            dtStatus status = DT_FAILURE;
            auto replacement = CreateNavMesh(asset.meshParameters, status);
            if (!replacement)
            {
                error = "Detour could not initialize the navigation mesh";
                return false;
            }
            for (auto& tile : asset.tiles)
            {
                if (!AddTile(*replacement, tile, error))
                {
                    return false;
                }
            }
            auto replacementQuery = std::make_unique<dtNavMeshQuery>();
            status = replacementQuery->init(replacement.get(), static_cast<int>(asset.settings.queryNodePoolSize));
            if (dtStatusFailed(status))
            {
                error = "Detour could not initialize the path query";
                return false;
            }
            CancelRequests();
            results.clear();
            entityRequests.clear();
            settings = asset.settings;
            hasRegion = true;
            geometryFingerprint = asset.geometryFingerprint;
            mesh = std::move(replacement);
            query = std::move(replacementQuery);
            error.clear();
            return true;
        }

        bool BeginBake(std::shared_ptr<const NavigationGeometrySnapshot> snapshot,
            const NavMeshRegionComponent& region, uint64_t generation)
        {
            WaitForBake();
            lastError.clear();
            progress = BakeProgress{};
            std::string validationError;
            if (!snapshot || snapshot->Empty())
            {
                lastError = "Navigation bake requires non-empty selected geometry";
            }
            else if (!Validate(region, validationError))
            {
                lastError = validationError;
            }
            if (!lastError.empty())
            {
                progress.error = lastError;
                return false;
            }

            auto state = std::make_shared<BakeState>();
            state->snapshot = std::move(snapshot);
            state->settings = region;
            state->meshParameters = CalculateMeshParameters(region);
            state->sceneGeneration = generation;
            state->grid = CalculateTileGrid(region);
            state->totalTiles = static_cast<size_t>(state->grid.x) * static_cast<size_t>(state->grid.z);
            state->started = std::chrono::steady_clock::now();
            dtStatus status = DT_FAILURE;
            state->staging = CreateNavMesh(state->meshParameters, status);
            if (!state->staging || state->totalTiles == 0)
            {
                lastError = "Detour could not initialize the bake grid";
                progress.error = lastError;
                return false;
            }
            settings = region;
            hasRegion = true;
            sceneGeneration = generation;
            progress.active = true;
            progress.totalTiles = state->totalTiles;
            bake = std::move(state);
            return true;
        }

        void ScheduleBakeJobs()
        {
            if (!bake || bake->cancellation.load(std::memory_order_relaxed))
            {
                return;
            }
            while (bake->active.size() < MaximumConcurrentBakeJobs && bake->nextTile < bake->totalTiles)
            {
                const size_t linear = bake->nextTile++;
                const int32_t tileX = static_cast<int32_t>(linear % static_cast<size_t>(bake->grid.x));
                const int32_t tileZ = static_cast<int32_t>(linear / static_cast<size_t>(bake->grid.x));
                auto state = bake;
                try
                {
                    state->active.push_back(jobs.Submit([state, tileX, tileZ]
                    {
                        TileBuildResult result;
                        try
                        {
                            result = BuildTile(*state->snapshot, state->settings, tileX, tileZ,
                                state->sceneGeneration, &state->cancellation);
                        }
                        catch (const std::exception& error)
                        {
                            result.x = tileX;
                            result.z = tileZ;
                            result.sceneGeneration = state->sceneGeneration;
                            result.revision = state->settings.revision;
                            result.error = error.what();
                        }
                        catch (...)
                        {
                            result.x = tileX;
                            result.z = tileZ;
                            result.sceneGeneration = state->sceneGeneration;
                            result.revision = state->settings.revision;
                            result.error = "Unknown navigation bake error";
                        }
                        std::lock_guard lock(state->resultMutex);
                        state->results.push_back(std::move(result));
                    }, JobSystem::Priority::Normal));
                }
                catch (const std::exception& error)
                {
                    state->failed = true;
                    state->cancellation.store(true, std::memory_order_relaxed);
                    lastError = error.what();
                    progress.error = lastError;
                    break;
                }
            }
        }

        void ReapBakeJobs()
        {
            if (!bake)
            {
                return;
            }
            for (size_t index = 0; index < bake->active.size();)
            {
                if (!bake->active[index].IsComplete())
                {
                    ++index;
                    continue;
                }
                jobs.Wait(bake->active[index]);
                bake->active.erase(bake->active.begin() + static_cast<std::ptrdiff_t>(index));
            }
        }

        void PublishBakeResults()
        {
            if (!bake)
            {
                return;
            }
            std::vector<TileBuildResult> completed;
            {
                std::lock_guard lock(bake->resultMutex);
                completed.swap(bake->results);
            }
            for (auto& result : completed)
            {
                ++bake->receivedTiles;
                if (result.sceneGeneration != sceneGeneration || result.revision != bake->settings.revision)
                {
                    bake->failed = true;
                    bake->cancellation.store(true, std::memory_order_relaxed);
                    lastError = "Stale navigation bake result was discarded";
                    progress.error = lastError;
                    continue;
                }
                if (result.cancelled)
                {
                    continue;
                }
                if (!result.error.empty())
                {
                    bake->failed = true;
                    bake->cancellation.store(true, std::memory_order_relaxed);
                    lastError = result.error;
                    progress.error = lastError;
                    continue;
                }
                bake->ready.push_back(std::move(result));
            }
            progress.completedTiles = bake->receivedTiles;

            size_t published = 0;
            while (!bake->ready.empty() && published < MaximumPublishedTilesPerFrame && !bake->failed)
            {
                auto result = std::move(bake->ready.front());
                bake->ready.pop_front();
                if (!result.data.empty())
                {
                    NavigationTileData tile;
                    tile.x = result.x;
                    tile.z = result.z;
                    tile.data = std::move(result.data);
                    std::string error;
                    if (!AddTile(*bake->staging, tile, error))
                    {
                        bake->failed = true;
                        bake->cancellation.store(true, std::memory_order_relaxed);
                        lastError = error;
                        progress.error = error;
                        break;
                    }
                }
                ++bake->processedTiles;
                ++published;
            }
            progress.publishedTiles = bake->processedTiles;
            progress.elapsedSeconds = std::chrono::duration<double>(
                std::chrono::steady_clock::now() - bake->started).count();
        }

        void FinishBakeIfReady()
        {
            if (!bake)
            {
                return;
            }
            ReapBakeJobs();
            if (bake->cancellation.load(std::memory_order_relaxed))
            {
                if (!bake->active.empty())
                {
                    return;
                }
                progress.elapsedSeconds = std::chrono::duration<double>(
                    std::chrono::steady_clock::now() - bake->started).count();
                bake.reset();
                progress.active = false;
                return;
            }
            if (bake->receivedTiles != bake->totalTiles || bake->processedTiles != bake->totalTiles ||
                bake->nextTile != bake->totalTiles || !bake->active.empty() || !bake->ready.empty())
            {
                return;
            }

            auto replacementQuery = std::make_unique<dtNavMeshQuery>();
            const dtStatus status = replacementQuery->init(bake->staging.get(),
                static_cast<int>(bake->settings.queryNodePoolSize));
            if (dtStatusFailed(status))
            {
                lastError = "Detour could not initialize the baked path query";
                progress.error = lastError;
                progress.active = false;
                bake.reset();
                return;
            }
            CancelRequests();
            results.clear();
            entityRequests.clear();
            geometryFingerprint = bake->snapshot->Fingerprint();
            mesh = std::move(bake->staging);
            query = std::move(replacementQuery);
            progress.active = false;
            lastError.clear();
            bake.reset();
        }

        void PumpBake()
        {
            if (!bake)
            {
                return;
            }
            ZoneScopedN("Navigation bake publish");
            ScheduleBakeJobs();
            PublishBakeResults();
            FinishBakeIfReady();
        }

        PathResult FindPath(uint64_t requestId, glm::vec3 start, glm::vec3 goal,
            const NavAgentComponent& agent) const
        {
            ZoneScopedN("Navigation path query");
            PathResult result;
            result.requestId = requestId;
            result.sceneGeneration = sceneGeneration;
            result.requestedStart = start;
            result.requestedGoal = goal;
            std::string validationError;
            if (!mesh || !query)
            {
                result.error = "Navigation mesh is not available";
                return result;
            }
            if (!Validate(agent, validationError))
            {
                result.error = validationError;
                return result;
            }
            const glm::vec3 recastStart = EngineToRecast(start);
            const glm::vec3 recastGoal = EngineToRecast(goal);
            if (!std::isfinite(recastStart.x) || !std::isfinite(recastStart.y) || !std::isfinite(recastStart.z) ||
                !std::isfinite(recastGoal.x) || !std::isfinite(recastGoal.y) || !std::isfinite(recastGoal.z))
            {
                result.error = "Navigation path endpoints must be finite";
                return result;
            }
            const dtQueryFilter filter = MakeFilter(agent);
            const glm::vec3 extents = agent.searchExtents;
            dtPolyRef startReference = 0;
            dtPolyRef goalReference = 0;
            glm::vec3 nearestStart(0.0f);
            glm::vec3 nearestGoal(0.0f);
            dtStatus status = query->findNearestPoly(&recastStart.x, &extents.x, &filter,
                &startReference, &nearestStart.x);
            if (dtStatusFailed(status) || startReference == 0)
            {
                result.error = "Navigation start does not project to an allowed polygon";
                return result;
            }
            result.projectedStart = RecastToEngine(nearestStart);
            result.hasProjectedStart = true;
            status = query->findNearestPoly(&recastGoal.x, &extents.x, &filter,
                &goalReference, &nearestGoal.x);
            if (dtStatusFailed(status) || goalReference == 0)
            {
                result.error = "Navigation goal does not project to an allowed polygon";
                return result;
            }
            result.projectedGoal = RecastToEngine(nearestGoal);
            result.hasProjectedGoal = true;

            std::vector<dtPolyRef> corridor(agent.maxPathPolygons);
            int corridorCount = 0;
            status = query->findPath(startReference, goalReference, &nearestStart.x, &nearestGoal.x,
                &filter, corridor.data(), &corridorCount, static_cast<int>(corridor.size()));
            if (dtStatusFailed(status) || corridorCount <= 0)
            {
                result.error = "Detour could not find a polygon corridor";
                return result;
            }
            corridor.resize(static_cast<size_t>(corridorCount));
            result.corridor.reserve(corridor.size());
            for (const dtPolyRef reference : corridor)
            {
                const dtMeshTile* tile = nullptr;
                const dtPoly* polygon = nullptr;
                if (dtStatusFailed(mesh->getTileAndPolyByRef(reference, &tile, &polygon)) ||
                    !tile || !polygon || polygon->vertCount == 0)
                {
                    continue;
                }
                glm::vec3 center(0.0f);
                for (int vertexIndex = 0; vertexIndex < polygon->vertCount; ++vertexIndex)
                {
                    const float* vertex = &tile->verts[polygon->verts[vertexIndex] * 3];
                    center += glm::vec3(vertex[0], vertex[1], vertex[2]);
                }
                result.corridor.push_back(RecastToEngine(center / static_cast<float>(polygon->vertCount)));
            }
            const bool partial = dtStatusDetail(status, DT_PARTIAL_RESULT) ||
                dtStatusDetail(status, DT_BUFFER_TOO_SMALL) || corridor.back() != goalReference;
            glm::vec3 straightGoal = nearestGoal;
            if (partial)
            {
                bool overPolygon = false;
                status = query->closestPointOnPoly(corridor.back(), &recastGoal.x, &straightGoal.x, &overPolygon);
                if (dtStatusFailed(status))
                {
                    result.error = "Detour could not project the partial path endpoint";
                    return result;
                }
            }
            std::vector<float> straight(static_cast<size_t>(agent.maxStraightPathPoints) * 3);
            int straightCount = 0;
            status = query->findStraightPath(&nearestStart.x, &straightGoal.x, corridor.data(), corridorCount,
                straight.data(), nullptr, nullptr, &straightCount, agent.maxStraightPathPoints);
            if (dtStatusFailed(status) || straightCount <= 0)
            {
                result.error = "Detour could not smooth the polygon corridor";
                return result;
            }
            result.waypoints.reserve(static_cast<size_t>(straightCount));
            for (int index = 0; index < straightCount; ++index)
            {
                const glm::vec3 point(straight[index * 3], straight[index * 3 + 1], straight[index * 3 + 2]);
                result.waypoints.push_back(RecastToEngine(point));
            }
            result.status = partial || dtStatusDetail(status, DT_BUFFER_TOO_SMALL)
                ? PathStatus::Partial : PathStatus::Complete;
            if (result.status == PathStatus::Partial)
            {
                result.error = "Navigation goal is unreachable or the path limit was reached";
            }
            return result;
        }

        void ProcessQueries(entt::registry& registry)
        {
            uint32_t processed = 0;
            while (!requests.empty() && processed < queryBudget)
            {
                Request request = std::move(requests.front());
                requests.pop_front();
                ++processed;
                PathResult result;
                if (request.sceneGeneration != sceneGeneration ||
                    (request.entity != entt::null && !registry.valid(request.entity)))
                {
                    result.requestId = request.id;
                    result.sceneGeneration = request.sceneGeneration;
                    result.status = PathStatus::Cancelled;
                    result.error = "Navigation request was invalidated by a scene change";
                }
                else
                {
                    result = FindPath(request.id, request.start, request.agent.destination, request.agent);
                }
                const auto current = entityRequests.find(request.entity);
                if (request.entity == entt::null || (current != entityRequests.end() && current->second == request.id))
                {
                    followers[request.entity] = FollowerState{ request.id, request.sceneGeneration, 0, 0.0f };
                }
                results[request.id] = std::move(result);
            }
        }

        std::optional<glm::vec3> MoveAroundAgents(entt::registry& registry, entt::entity entity,
            const NavAgentComponent& agent, const NavMeshFollowerComponent& follower,
            glm::vec3 position, glm::vec3 step) const
        {
            const glm::vec3 start = EngineToRecast(position - glm::vec3(0, follower.groundOffset, 0));
            const glm::vec3 extents(0.25f, (std::min)(agent.searchExtents.y, 1.0f), 0.25f);
            const auto filter = MakeFilter(agent);
            dtPolyRef startPolygon = 0;
            glm::vec3 projectedStart;
            const dtStatus status = query->findNearestPoly(&start.x, &extents.x, &filter, &startPolygon, &projectedStart.x);
            if (dtStatusFailed(status) || !startPolygon)
            {
                return std::nullopt;
            }

            const auto agents = registry.view<TransformComponent, NavAgentComponent, NavMeshFollowerComponent>();
            constexpr float angles[] = { 0.0f, 0.52f, -0.52f, 1.05f, -1.05f, 1.57f, -1.57f };
            const glm::vec2 origin(position.x, position.z);
            for (const float angle : angles)
            {
                const float cosine = std::cos(angle);
                const float sine = std::sin(angle);
                const glm::vec2 movement(step.x * cosine - step.z * sine, step.x * sine + step.z * cosine);
                const float movementSquared = glm::dot(movement, movement);
                if (movementSquared < 1.0e-10f)
                {
                    return std::nullopt;
                }

                const glm::vec3 target = EngineToRecast(glm::vec3(position.x + movement.x,
                    position.y - follower.groundOffset + step.y, position.z + movement.y));
                glm::vec3 moved;
                dtPolyRef visited[16];
                int count = 0;
                const dtStatus moveStatus = query->moveAlongSurface(startPolygon, &projectedStart.x, &target.x,
                    &filter, &moved.x, visited, &count, 16);
                if (dtStatusFailed(moveStatus) || dtStatusDetail(moveStatus, DT_BUFFER_TOO_SMALL) || count == 0 ||
                    std::abs(moved.x - target.x) > 0.001f || std::abs(moved.z - target.z) > 0.001f ||
                    dtStatusFailed(query->getPolyHeight(visited[count - 1], &moved.x, &moved.y)))
                {
                    continue;
                }

                const float floorHeight = position.y - follower.groundOffset;
                const float lowest = (std::min)(floorHeight, moved.y);
                const float highest = (std::max)(floorHeight, moved.y) + agent.height;
                bool blocked = false;
                for (const auto other : agents)
                {
                    const auto& otherFollower = agents.get<NavMeshFollowerComponent>(other);
                    if (other == entity || !otherFollower.avoidAgents)
                    {
                        continue;
                    }
                    const auto& otherAgent = agents.get<NavAgentComponent>(other);
                    const auto& otherPosition = agents.get<TransformComponent>(other).position;
                    const float otherFloor = otherPosition.y - otherFollower.groundOffset;
                    if (highest <= otherFloor || lowest >= otherFloor + otherAgent.height)
                    {
                        continue;
                    }
                    const glm::vec2 offset = glm::vec2(otherPosition.x, otherPosition.z) - origin;
                    const float forward = glm::dot(offset, movement);
                    const float fraction = std::clamp(forward / movementSquared, 0.0f, 1.0f);
                    const glm::vec2 gap = offset - movement * fraction;
                    const float separation = agent.radius + otherAgent.radius;
                    // When spawned overlapping, allow a step that increases the separation.
                    if (forward > 0.0f && glm::dot(gap, gap) < separation * separation)
                    {
                        blocked = true;
                        break;
                    }
                }
                if (!blocked)
                {
                    return RecastToEngine(moved) + glm::vec3(0, follower.groundOffset, 0);
                }
            }
            return std::nullopt;
        }

        void UpdateFollowers(entt::registry& registry, float deltaTime)
        {
            if (!playing || deltaTime <= 0.0f || !std::isfinite(deltaTime))
            {
                return;
            }
            for (const auto entity : registry.view<TransformComponent, NavAgentComponent, NavMeshFollowerComponent>())
            {
                auto& agent = registry.get<NavAgentComponent>(entity);
                auto& follower = registry.get<NavMeshFollowerComponent>(entity);
                auto state = followers.find(entity);
                if (state == followers.end())
                {
                    state = followers.emplace(entity, FollowerState{}).first;
                }
                const auto currentRequest = entityRequests.find(entity);
                const auto path = currentRequest != entityRequests.end() ? results.find(currentRequest->second) : results.end();
                const auto* body = registry.try_get<RigidbodyComponent>(entity);
                std::string validationError;
                if (!follower.enabled || !agent.hasDestination || !Validate(follower, validationError) ||
                    (body && body->IsDynamic()) || currentRequest == entityRequests.end() || path == results.end() ||
                    path->second.sceneGeneration != sceneGeneration || path->second.status != PathStatus::Complete)
                {
                    state->second.speed = 0.0f;
                    continue;
                }
                if (state->second.requestId != currentRequest->second || state->second.sceneGeneration != sceneGeneration)
                {
                    state->second = FollowerState{ currentRequest->second, sceneGeneration, 0, 0.0f };
                }
                const auto& points = path->second.waypoints;
                if (points.empty())
                {
                    state->second.speed = 0.0f;
                    agent.hasDestination = false;
                    continue;
                }
                auto& transform = registry.get<TransformComponent>(entity);
                state->second.speed = std::min(follower.speed, state->second.speed + follower.acceleration * deltaTime);
                float remainingTravel = state->second.speed * (follower.avoidAgents ? (std::min)(deltaTime, 0.05f) : deltaTime);
                while (state->second.waypoint < points.size() && remainingTravel > 0.0f)
                {
                    const size_t waypoint = state->second.waypoint;
                    const glm::vec3 target = points[waypoint] + glm::vec3(0.0f, follower.groundOffset, 0.0f);
                    glm::vec3 offset = target - transform.position;
                    if (follower.avoidAgents)
                    {
                        offset.y = 0.0f;
                    }
                    const float distance = glm::length(offset);
                    const bool finalPoint = waypoint + 1 == points.size();
                    const float tolerance = finalPoint
                        ? std::max(follower.stoppingDistance, follower.waypointTolerance) : follower.waypointTolerance;
                    if (!std::isfinite(distance) || distance <= tolerance)
                    {
                        if (finalPoint)
                        {
                            state->second.speed = 0.0f;
                            agent.hasDestination = false;
                            break;
                        }
                        ++state->second.waypoint;
                        continue;
                    }
                    glm::vec3 direction = offset / distance;
                    const float movement = std::min(distance, remainingTravel);
                    std::optional<glm::vec3> steeredPosition;
                    if (follower.avoidAgents)
                    {
                        steeredPosition = MoveAroundAgents(registry, entity, agent, follower,
                            transform.position, direction * movement);
                        if (!steeredPosition)
                        {
                            break;
                        }
                        direction = *steeredPosition - transform.position;
                    }
                    if (std::abs(direction.x) + std::abs(direction.z) > 0.0001f)
                    {
                        const float desiredYaw = std::atan2(direction.x, direction.z) + follower.facingYawOffset;
                        const float difference = WrapAngle(desiredYaw - transform.rotation.y);
                        if (std::abs(difference) <= follower.turnTolerance)
                        {
                            transform.rotation.y = desiredYaw;
                        }
                        else
                        {
                            const float maximumTurn = follower.turnSpeed * deltaTime;
                            transform.rotation.y += std::clamp(difference, -maximumTurn, maximumTurn);
                            transform.rotation.y = WrapAngle(transform.rotation.y);
                        }
                    }
                    if (steeredPosition)
                    {
                        transform.position = *steeredPosition;
                    }
                    else
                    {
                        transform.position += direction * movement;
                        const auto surface = FindNearestPoint(transform.position, agent);
                        if (surface)
                        {
                            transform.position.y = surface->y + follower.groundOffset;
                        }
                    }
                    remainingTravel -= movement;
                    if (movement >= distance && !steeredPosition)
                    {
                        if (finalPoint)
                        {
                            state->second.speed = 0.0f;
                            agent.hasDestination = false;
                            break;
                        }
                        ++state->second.waypoint;
                    }
                }
            }
        }
    };

    NavigationSystem::NavigationSystem(JobSystem& jobs, ResourceManager& resources, std::filesystem::path assetRoot)
        : mImpl(std::make_unique<Impl>(jobs, resources, std::move(assetRoot)))
    {
    }

    NavigationSystem::~NavigationSystem()
    {
        Shutdown();
    }

    void NavigationSystem::Shutdown()
    {
        if (!mImpl || mImpl->shutdown)
        {
            return;
        }
        mImpl->WaitForBake();
        mImpl->CancelRequests();
        mImpl->query.reset();
        mImpl->mesh.reset();
        mImpl->shutdown = true;
    }

    void NavigationSystem::Reset()
    {
        mAutoBakePending = false;
        mAutoSavePending = false;
        mImpl->Reset();
    }

    void NavigationSystem::OnSceneReady(entt::registry& registry, uint64_t sceneGeneration)
    {
        mImpl->Reset();
        mAutoBakePending = false;
        mAutoSavePending = false;
        mImpl->shutdown = false;
        mImpl->sceneGeneration = sceneGeneration;
        for (const auto entity : registry.view<NavMeshRegionComponent>())
        {
            mImpl->settings = registry.get<NavMeshRegionComponent>(entity);
            mImpl->hasRegion = true;
            break;
        }
        if (!mImpl->hasRegion || mImpl->settings.assetPath.empty())
        {
            return;
        }
        const auto file = mImpl->Resolve(AssetPaths::FromUtf8(mImpl->settings.assetPath));
        if (!std::filesystem::is_regular_file(file))
        {
            mImpl->lastError = "Navigation asset is missing; bake will start after resources finish loading";
            mAutoBakePending = true;
            return;
        }
        NavMeshAssetData asset;
        std::string error;
        const NavMeshRegionComponent expected = mImpl->settings;
        if (!NavMeshAsset::Load(file, asset, error) || !mImpl->InstallAsset(std::move(asset), &expected, error))
        {
            mImpl->lastError = error;
            mAutoBakePending = true;
        }
    }

    void NavigationSystem::BeginPlay()
    {
        mImpl->playing = true;
    }

    void NavigationSystem::EndPlay()
    {
        mImpl->playing = false;
        for (auto& [entity, state] : mImpl->followers)
        {
            state.speed = 0.0f;
        }
    }

    void NavigationSystem::Update(entt::registry& registry, const FrameContext& context)
    {
        if (mImpl->shutdown)
        {
            return;
        }
        mImpl->PumpBake();
        if (mAutoBakePending && mImpl->hasRegion && !mImpl->resources.HasPendingLoads())
        {
            mAutoBakePending = false;
            auto snapshot = std::make_shared<NavigationGeometrySnapshot>(CaptureGeometry(registry, mImpl->resources));
            if (snapshot->diagnostics.unavailableMeshes != 0)
            {
                mImpl->lastError = "Navigation bake skipped: " +
                    std::to_string(snapshot->diagnostics.unavailableMeshes) + " source meshes are unavailable";
            }
            else
            {
                mAutoSavePending = BeginBake(std::move(snapshot), mImpl->settings, mImpl->sceneGeneration);
            }
        }
        if (mAutoSavePending && !IsBakeActive())
        {
            mAutoSavePending = false;
            if (HasNavMesh())
            {
                std::string error;
                if (!SaveAsset(AssetPaths::FromUtf8(mImpl->settings.assetPath), error))
                {
                    mImpl->lastError = error;
                }
            }
        }
        mImpl->ProcessQueries(registry);
        mImpl->UpdateFollowers(registry, context.timer.DeltaTime());
    }

    bool NavigationSystem::BeginBake(const entt::registry& registry, uint64_t sceneGeneration)
    {
        if (mImpl->resources.HasPendingLoads())
        {
            mImpl->lastError = "Wait for project resources to finish loading before baking navigation";
            return false;
        }
        const NavMeshRegionComponent* region = nullptr;
        for (const auto entity : registry.view<NavMeshRegionComponent>())
        {
            if (region)
            {
                mImpl->lastError = "Only one NavMeshRegionComponent is supported per scene";
                return false;
            }
            region = &registry.get<NavMeshRegionComponent>(entity);
        }
        if (!region)
        {
            mImpl->lastError = "Navigation bake requires NavMeshRegionComponent";
            return false;
        }
        auto snapshot = std::make_shared<NavigationGeometrySnapshot>(CaptureGeometry(registry, mImpl->resources));
        if (snapshot->diagnostics.unavailableMeshes != 0)
        {
            mImpl->lastError = "Navigation bake skipped: " +
                std::to_string(snapshot->diagnostics.unavailableMeshes) + " source meshes are unavailable";
            return false;
        }
        return BeginBake(std::move(snapshot), *region, sceneGeneration);
    }

    bool NavigationSystem::BeginBake(std::shared_ptr<const NavigationGeometrySnapshot> snapshot,
        const NavMeshRegionComponent& settings, uint64_t sceneGeneration)
    {
        mAutoBakePending = false;
        mAutoSavePending = false;
        return mImpl->BeginBake(std::move(snapshot), settings, sceneGeneration);
    }

    void NavigationSystem::CancelBake()
    {
        if (mImpl->bake)
        {
            mImpl->bake->cancellation.store(true, std::memory_order_relaxed);
        }
    }

    bool NavigationSystem::IsBakeActive() const
    {
        return mImpl->bake != nullptr;
    }

    BakeProgress NavigationSystem::GetBakeProgress() const
    {
        return mImpl->progress;
    }

    bool NavigationSystem::SaveAsset(const std::filesystem::path& file, std::string& error) const
    {
        error.clear();
        if (!mImpl->mesh || !mImpl->hasRegion || mImpl->bake)
        {
            error = mImpl->bake ? "Wait for the navigation bake to finish" : "Navigation mesh is not available";
            return false;
        }
        NavMeshAssetData asset;
        asset.settings = mImpl->settings;
        asset.meshParameters = CalculateMeshParameters(mImpl->settings);
        asset.geometryFingerprint = mImpl->geometryFingerprint;
        const dtNavMesh& currentMesh = *mImpl->mesh;
        for (int index = 0; index < currentMesh.getMaxTiles(); ++index)
        {
            const dtMeshTile* source = currentMesh.getTile(index);
            if (!source || !source->header || !source->data || source->dataSize <= 0)
            {
                continue;
            }
            NavigationTileData tile;
            tile.x = source->header->x;
            tile.z = source->header->y;
            tile.reference = currentMesh.getTileRef(source);
            tile.data.assign(source->data, source->data + source->dataSize);
            asset.tiles.push_back(std::move(tile));
        }
        if (asset.tiles.empty())
        {
            error = "Navigation mesh has no tiles to save";
            return false;
        }
        return NavMeshAsset::Save(mImpl->Resolve(file), asset, error);
    }

    bool NavigationSystem::LoadAsset(const std::filesystem::path& file, std::string& error)
    {
        NavMeshAssetData asset;
        if (!NavMeshAsset::Load(mImpl->Resolve(file), asset, error))
        {
            return false;
        }
        if (!mImpl->InstallAsset(std::move(asset), nullptr, error))
        {
            return false;
        }
        mImpl->lastError.clear();
        mAutoBakePending = false;
        mAutoSavePending = false;
        return true;
    }

    bool NavigationSystem::HasNavMesh() const
    {
        return mImpl->mesh && mImpl->query;
    }

    const NavMeshRegionComponent* NavigationSystem::GetRegionSettings() const
    {
        return mImpl->hasRegion ? &mImpl->settings : nullptr;
    }

    const std::string& NavigationSystem::GetLastError() const
    {
        return mImpl->lastError;
    }

    uint64_t NavigationSystem::SetDestination(entt::registry& registry, entt::entity entity, glm::vec3 destination)
    {
        if (!registry.valid(entity))
        {
            return 0;
        }
        auto& agent = registry.get_or_emplace<NavAgentComponent>(entity);
        agent.destination = destination;
        agent.hasDestination = true;
        return RequestPath(registry, entity);
    }

    uint64_t NavigationSystem::RequestPath(entt::registry& registry, entt::entity entity)
    {
        if (!registry.valid(entity))
        {
            return 0;
        }
        const auto* transform = registry.try_get<TransformComponent>(entity);
        auto* agent = registry.try_get<NavAgentComponent>(entity);
        if (!transform || !agent)
        {
            return 0;
        }
        std::string validationError;
        if (!agent->hasDestination || !Validate(*agent, validationError))
        {
            mImpl->lastError = agent->hasDestination ? validationError : "Navigation agent has no destination";
            return 0;
        }
        const uint64_t id = mImpl->nextRequestId++;
        Impl::Request request;
        request.id = id;
        request.sceneGeneration = mImpl->sceneGeneration;
        request.entity = entity;
        request.start = transform->position;
        request.agent = *agent;
        mImpl->requests.push_back(std::move(request));
        mImpl->entityRequests[entity] = id;
        PathResult pending;
        pending.requestId = id;
        pending.sceneGeneration = mImpl->sceneGeneration;
        pending.status = PathStatus::Pending;
        mImpl->results[id] = std::move(pending);
        mImpl->followers[entity] = Impl::FollowerState{ id, mImpl->sceneGeneration, 0, 0.0f };
        return id;
    }

    void NavigationSystem::Cancel(entt::entity entity)
    {
        const auto found = mImpl->entityRequests.find(entity);
        if (found != mImpl->entityRequests.end())
        {
            const auto result = mImpl->results.find(found->second);
            if (result != mImpl->results.end())
            {
                result->second.status = PathStatus::Cancelled;
                result->second.waypoints.clear();
            }
        }
        mImpl->requests.erase(std::remove_if(mImpl->requests.begin(), mImpl->requests.end(),
            [entity](const Impl::Request& request)
            {
                return request.entity == entity;
            }), mImpl->requests.end());
        mImpl->followers[entity].speed = 0.0f;
    }

    const PathResult* NavigationSystem::GetPath(entt::entity entity) const
    {
        const auto found = mImpl->entityRequests.find(entity);
        return found == mImpl->entityRequests.end() ? nullptr : GetPath(found->second);
    }

    const PathResult* NavigationSystem::GetPath(uint64_t requestId) const
    {
        const auto found = mImpl->results.find(requestId);
        return found == mImpl->results.end() ? nullptr : &found->second;
    }

    PathResult NavigationSystem::FindPath(glm::vec3 start, glm::vec3 goal, const NavAgentComponent& agent) const
    {
        return mImpl->FindPath(0, start, goal, agent);
    }

    std::optional<glm::vec3> NavigationSystem::FindNearestPoint(glm::vec3 position,
        const NavAgentComponent& agent) const
    {
        return mImpl->FindNearestPoint(position, agent);
    }

    RaycastResult NavigationSystem::Raycast(glm::vec3 start, glm::vec3 goal, const NavAgentComponent& agent) const
    {
        RaycastResult result;
        result.position = goal;
        if (!mImpl->mesh || !mImpl->query)
        {
            return result;
        }
        const glm::vec3 recastStart = EngineToRecast(start);
        const glm::vec3 recastGoal = EngineToRecast(goal);
        const dtQueryFilter filter = MakeFilter(agent);
        dtPolyRef startReference = 0;
        glm::vec3 nearestStart(0.0f);
        dtStatus status = mImpl->query->findNearestPoly(&recastStart.x, &agent.searchExtents.x,
            &filter, &startReference, &nearestStart.x);
        if (dtStatusFailed(status) || startReference == 0)
        {
            return result;
        }
        float fraction = FLT_MAX;
        glm::vec3 normal(0.0f);
        status = mImpl->query->raycast(startReference, &nearestStart.x, &recastGoal.x, &filter,
            &fraction, &normal.x, nullptr, nullptr, 0);
        if (dtStatusFailed(status))
        {
            return result;
        }
        result.hit = fraction != FLT_MAX;
        result.fraction = result.hit ? fraction : 1.0f;
        const glm::vec3 recastHit = nearestStart + (recastGoal - nearestStart) * result.fraction;
        result.position = RecastToEngine(recastHit);
        result.normal = RecastToEngine(normal);
        return result;
    }

    void NavigationSystem::SetQueryBudget(uint32_t maximumQueriesPerFrame)
    {
        mImpl->queryBudget = std::max(1u, maximumQueriesPerFrame);
    }

    void NavigationSystem::DrawDebug(entt::registry& registry, IRenderAdapter& renderer)
    {
        const auto& options = mImpl->debugOptions;
        if (!options.enabled)
        {
            return;
        }
        ZoneScopedN("Navigation debug geometry");
        NavigationDebugGeometry geometry;
        if (mImpl->mesh)
        {
            NavigationDebugRenderer::AppendNavMesh(*mImpl->mesh, geometry, options);
        }
        if (options.showSources)
        {
            NavigationDebugRenderer::AppendSources(registry, mImpl->resources, geometry);
        }
        for (const auto entity : registry.view<NavAgentComponent>())
        {
            const PathResult* path = GetPath(entity);
            if (path)
            {
                NavigationDebugRenderer::AppendPath(*path, geometry, options);
            }
        }
        renderer.DrawDebugTriangles(geometry.triangles);
        renderer.DrawDebugLines(geometry.lines);
    }

    NavigationDebugOptions& NavigationSystem::GetDebugOptions()
    {
        return mImpl->debugOptions;
    }

    const NavigationDebugOptions& NavigationSystem::GetDebugOptions() const
    {
        return mImpl->debugOptions;
    }
}
