#pragma once

#include <array>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include <entt/entt.hpp>
#include <glm/glm.hpp>

namespace Navigation
{
    constexpr uint32_t AreaCount = 16;
    constexpr uint32_t CoordinateVersion = 1;
    constexpr const char* UpstreamCommit = "9f4ce64458dfae86e1239c525ddc219c4e9e06f1";

    enum class Area : uint8_t
    {
        Null = 0,
        Walkable = 1,
        Water = 2,
        Custom = 3
    };

    constexpr uint16_t AreaFlag(Area area)
    {
        return static_cast<uint16_t>(1u << static_cast<uint8_t>(area));
    }

    constexpr uint16_t DefaultAreaFlags = static_cast<uint16_t>(AreaFlag(Area::Walkable) | AreaFlag(Area::Water));

    using AreaCosts = std::array<float, AreaCount>;

    inline AreaCosts DefaultAreaCosts()
    {
        AreaCosts costs{};
        costs.fill(1.0f);
        costs[static_cast<size_t>(Area::Water)] = 2.0f;
        return costs;
    }

    struct NavMeshSourceComponent
    {
        bool included = true;
        Area area = Area::Walkable;
        bool obstacleColumn = false;
        float obstacleColumnHeight = 32.0f;
        std::optional<float> maxWadingDepth;
    };

    struct NavMeshRegionComponent
    {
        glm::vec3 boundsMin = glm::vec3(-32.0f, -4.0f, -32.0f);
        glm::vec3 boundsMax = glm::vec3(32.0f, 8.0f, 32.0f);
        float cellSize = 0.25f;
        float cellHeight = 0.15f;
        uint32_t tileSize = 64;
        float agentRadius = 0.5f;
        float agentHeight = 2.0f;
        float agentMaxClimb = 0.4f;
        float agentMaxSlope = 45.0f;
        float regionMinSize = 8.0f;
        float regionMergeSize = 20.0f;
        float edgeMaxLength = 12.0f;
        float edgeMaxError = 1.3f;
        uint32_t verticesPerPolygon = 6;
        float detailSampleDistance = 6.0f;
        float detailSampleMaxError = 1.0f;
        uint32_t queryNodePoolSize = 4096;
        std::string assetPath = "Assets/Navigation/Main.lsnavmesh";
        AreaCosts areaCosts = DefaultAreaCosts();
        uint64_t revision = 1;
    };

    struct NavAgentComponent
    {
        float radius = 0.5f;
        float height = 2.0f;
        glm::vec3 destination = glm::vec3(0.0f);
        bool hasDestination = false;
        uint16_t allowedAreas = DefaultAreaFlags;
        AreaCosts areaCosts = DefaultAreaCosts();
        glm::vec3 searchExtents = glm::vec3(2.0f, 4.0f, 2.0f);
        uint32_t maxPathPolygons = 256;
        uint32_t maxStraightPathPoints = 256;
    };

    struct NavMeshFollowerComponent
    {
        bool enabled = true;
        float groundOffset = 0.0f;
        float speed = 3.5f;
        float acceleration = 12.0f;
        float stoppingDistance = 0.1f;
        float waypointTolerance = 0.15f;
        float turnSpeed = 10.0f;
        float turnTolerance = 0.08f;
        float facingYawOffset = 0.0f;
        bool avoidAgents = false;
    };

    enum class PathStatus
    {
        Pending,
        Complete,
        Partial,
        Failed,
        Cancelled
    };

    struct PathResult
    {
        uint64_t requestId = 0;
        uint64_t sceneGeneration = 0;
        PathStatus status = PathStatus::Failed;
        std::vector<glm::vec3> waypoints;
        std::vector<glm::vec3> corridor;
        glm::vec3 requestedStart = glm::vec3(0.0f);
        glm::vec3 requestedGoal = glm::vec3(0.0f);
        glm::vec3 projectedStart = glm::vec3(0.0f);
        glm::vec3 projectedGoal = glm::vec3(0.0f);
        bool hasProjectedStart = false;
        bool hasProjectedGoal = false;
        std::string error;
    };

    struct RaycastResult
    {
        bool hit = false;
        float fraction = 1.0f;
        glm::vec3 position = glm::vec3(0.0f);
        glm::vec3 normal = glm::vec3(0.0f);
    };

    struct BakeProgress
    {
        bool active = false;
        size_t completedTiles = 0;
        size_t totalTiles = 0;
        size_t publishedTiles = 0;
        double elapsedSeconds = 0.0;
        std::string error;
    };

    bool Validate(const NavMeshRegionComponent& settings, std::string& error);
    bool Validate(const NavAgentComponent& agent, std::string& error);
    bool Validate(const NavMeshFollowerComponent& follower, std::string& error);

    glm::vec3 EngineToRecast(glm::vec3 position);
    glm::vec3 RecastToEngine(glm::vec3 position);
}
