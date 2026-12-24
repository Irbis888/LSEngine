#include "NavigationTypes.h"

#include <algorithm>
#include <cmath>

namespace Navigation
{
    namespace
    {
        bool Finite(glm::vec3 value)
        {
            return std::isfinite(value.x) && std::isfinite(value.y) && std::isfinite(value.z);
        }

        bool Positive(float value)
        {
            return std::isfinite(value) && value > 0.0f;
        }

        bool NonNegative(float value)
        {
            return std::isfinite(value) && value >= 0.0f;
        }

        bool ValidCosts(const AreaCosts& costs)
        {
            return std::all_of(costs.begin(), costs.end(), [](float cost)
            {
                return Positive(cost);
            });
        }
    }

    glm::vec3 EngineToRecast(glm::vec3 position)
    {
        return glm::vec3(position.x, position.y, -position.z);
    }

    glm::vec3 RecastToEngine(glm::vec3 position)
    {
        return glm::vec3(position.x, position.y, -position.z);
    }

    bool Validate(const NavMeshRegionComponent& settings, std::string& error)
    {
        error.clear();
        if (!Finite(settings.boundsMin) || !Finite(settings.boundsMax) ||
            settings.boundsMin.x >= settings.boundsMax.x || settings.boundsMin.y >= settings.boundsMax.y ||
            settings.boundsMin.z >= settings.boundsMax.z)
        {
            error = "Navigation bounds must be finite and increasing";
            return false;
        }
        if (!Positive(settings.cellSize) || !Positive(settings.cellHeight) || settings.cellSize > 4.0f ||
            settings.cellHeight > 4.0f)
        {
            error = "Navigation cell dimensions must be in (0, 4]";
            return false;
        }
        if (settings.tileSize < 8 || settings.tileSize > 1024)
        {
            error = "Navigation tile size must be in [8, 1024]";
            return false;
        }
        const glm::vec3 dimensions = settings.boundsMax - settings.boundsMin;
        const double tileWidth = static_cast<double>(settings.tileSize) * settings.cellSize;
        const double tileCountX = std::ceil(static_cast<double>(dimensions.x) / tileWidth);
        const double tileCountZ = std::ceil(static_cast<double>(dimensions.z) / tileWidth);
        if (tileCountX * tileCountZ > 65536.0)
        {
            error = "Navigation bounds exceed 65536 tiles";
            return false;
        }
        if (!NonNegative(settings.agentRadius) || !Positive(settings.agentHeight) ||
            !NonNegative(settings.agentMaxClimb) || settings.agentHeight < 3.0f * settings.cellHeight)
        {
            error = "Agent height must be positive and at least three cell heights";
            return false;
        }
        if (!std::isfinite(settings.agentMaxSlope) || settings.agentMaxSlope < 0.0f ||
            settings.agentMaxSlope >= 90.0f)
        {
            error = "Agent slope must be in [0, 90)";
            return false;
        }
        if (!NonNegative(settings.regionMinSize) || !NonNegative(settings.regionMergeSize) ||
            !NonNegative(settings.edgeMaxLength) || !NonNegative(settings.edgeMaxError) ||
            !NonNegative(settings.detailSampleMaxError) ||
            (!Positive(settings.detailSampleDistance) && settings.detailSampleDistance != 0.0f) ||
            (settings.detailSampleDistance > 0.0f && settings.detailSampleDistance < 0.9f))
        {
            error = "Navigation region, contour, or detail settings are invalid";
            return false;
        }
        if (settings.verticesPerPolygon < 3 || settings.verticesPerPolygon > 6)
        {
            error = "Navigation vertices per polygon must be in [3, 6]";
            return false;
        }
        if (settings.queryNodePoolSize == 0 || settings.queryNodePoolSize > 65535)
        {
            error = "Navigation query node pool must be in [1, 65535]";
            return false;
        }
        if (!ValidCosts(settings.areaCosts))
        {
            error = "Navigation area costs must be finite and positive";
            return false;
        }
        return true;
    }

    bool Validate(const NavAgentComponent& agent, std::string& error)
    {
        error.clear();
        if (!NonNegative(agent.radius) || !Positive(agent.height) || !Finite(agent.destination) ||
            !Finite(agent.searchExtents) || agent.searchExtents.x <= 0.0f || agent.searchExtents.y <= 0.0f ||
            agent.searchExtents.z <= 0.0f)
        {
            error = "Navigation agent dimensions and search extents must be valid";
            return false;
        }
        if (agent.allowedAreas == 0 || agent.maxPathPolygons == 0 || agent.maxPathPolygons > 65535 ||
            agent.maxStraightPathPoints == 0 || agent.maxStraightPathPoints > 65535 || !ValidCosts(agent.areaCosts))
        {
            error = "Navigation agent filters and path limits are invalid";
            return false;
        }
        return true;
    }

    bool Validate(const NavMeshFollowerComponent& follower, std::string& error)
    {
        error.clear();
        if (!NonNegative(follower.groundOffset) || !Positive(follower.speed) || !Positive(follower.acceleration) ||
            !NonNegative(follower.stoppingDistance) || !Positive(follower.waypointTolerance) ||
            !Positive(follower.turnSpeed) || !NonNegative(follower.turnTolerance) ||
            !std::isfinite(follower.facingYawOffset))
        {
            error = "Navigation follower settings are invalid";
            return false;
        }
        return true;
    }
}
