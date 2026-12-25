#include "NavigationScriptBindings.h"

#include "NavigationSystem.h"

#include <lua.h>
#include <lauxlib.h>

#include <cmath>
#include <cstdint>
#include <limits>
#include <stdexcept>
#include <string>

namespace Navigation::ScriptBindings
{
    namespace
    {
        struct BindingContext
        {
            NavigationSystem* navigation = nullptr;
            entt::registry* registry = nullptr;
            EntityReader readEntity = nullptr;
            VectorReader readVector = nullptr;
            VectorWriter writeVector = nullptr;
            CallbackValidator requireCallback = nullptr;
        };

        BindingContext& Context(lua_State* state)
        {
            auto* context = static_cast<BindingContext*>(lua_touserdata(state, lua_upvalueindex(1)));
            if (!context || !context->navigation || !context->registry)
            {
                throw std::runtime_error("Navigation is unavailable");
            }
            context->requireCallback(state);
            return *context;
        }

        double Number(lua_State* state, int index)
        {
            if (lua_type(state, index) != LUA_TNUMBER)
            {
                throw std::runtime_error("Expected a finite number");
            }
            const double value = lua_tonumber(state, index);
            if (!std::isfinite(value))
            {
                throw std::runtime_error("Expected a finite number");
            }
            return value;
        }

        float Float(lua_State* state, int index)
        {
            const double value = Number(state, index);
            if (std::abs(value) > (std::numeric_limits<float>::max)())
            {
                throw std::runtime_error("Number exceeds float range");
            }
            return static_cast<float>(value);
        }

        uint32_t Unsigned(lua_State* state, int index, uint32_t maximum, const char* field)
        {
            const double value = Number(state, index);
            if (value < 0.0 || value > maximum || std::trunc(value) != value)
            {
                throw std::runtime_error(std::string(field) + " must be an integer in range");
            }
            return static_cast<uint32_t>(value);
        }

        const char* StatusName(PathStatus status)
        {
            switch (status)
            {
            case PathStatus::Pending:
                return "Pending";
            case PathStatus::Complete:
                return "Complete";
            case PathStatus::Partial:
                return "Partial";
            case PathStatus::Failed:
                return "Failed";
            case PathStatus::Cancelled:
                return "Cancelled";
            }
            return "Failed";
        }

        void SetString(lua_State* state, const char* field, const std::string& value)
        {
            lua_pushlstring(state, value.data(), value.size());
            lua_setfield(state, -2, field);
        }

        void PushPoints(lua_State* state, const BindingContext& context,
            const std::vector<glm::vec3>& points)
        {
            lua_createtable(state, static_cast<int>(points.size()), 0);
            int index = 1;
            for (const glm::vec3 point : points)
            {
                context.writeVector(state, point);
                lua_rawseti(state, -2, index);
                ++index;
            }
        }

        void PushPath(lua_State* state, const BindingContext& context, const PathResult& path)
        {
            lua_createtable(state, 0, 12);
            SetString(state, "status", StatusName(path.status));
            SetString(state, "error", path.error);
            lua_pushinteger(state, static_cast<lua_Integer>(path.requestId));
            lua_setfield(state, -2, "requestId");
            lua_pushinteger(state, static_cast<lua_Integer>(path.sceneGeneration));
            lua_setfield(state, -2, "sceneGeneration");
            PushPoints(state, context, path.waypoints);
            lua_setfield(state, -2, "waypoints");
            PushPoints(state, context, path.corridor);
            lua_setfield(state, -2, "corridor");
            context.writeVector(state, path.requestedStart);
            lua_setfield(state, -2, "requestedStart");
            context.writeVector(state, path.requestedGoal);
            lua_setfield(state, -2, "requestedGoal");
            if (path.hasProjectedStart)
            {
                context.writeVector(state, path.projectedStart);
                lua_setfield(state, -2, "projectedStart");
            }
            if (path.hasProjectedGoal)
            {
                context.writeVector(state, path.projectedGoal);
                lua_setfield(state, -2, "projectedGoal");
            }
            lua_pushboolean(state, path.hasProjectedStart);
            lua_setfield(state, -2, "hasProjectedStart");
            lua_pushboolean(state, path.hasProjectedGoal);
            lua_setfield(state, -2, "hasProjectedGoal");
        }

        NavAgentComponent ReadAgent(lua_State* state, int index)
        {
            NavAgentComponent agent;
            if (lua_isnoneornil(state, index))
            {
                return agent;
            }
            if (!lua_istable(state, index))
            {
                throw std::runtime_error("Navigation options must be a table or nil");
            }
            index = lua_absindex(state, index);
            lua_getfield(state, index, "allowedAreas");
            if (!lua_isnil(state, -1))
            {
                agent.allowedAreas = static_cast<uint16_t>(Unsigned(state, -1, 65535, "allowedAreas"));
            }
            lua_pop(state, 1);
            lua_getfield(state, index, "searchExtents");
            if (!lua_isnil(state, -1))
            {
                agent.searchExtents = Context(state).readVector(state, -1);
            }
            lua_pop(state, 1);
            lua_getfield(state, index, "maxPathPolygons");
            if (!lua_isnil(state, -1))
            {
                agent.maxPathPolygons = Unsigned(state, -1, 65535, "maxPathPolygons");
            }
            lua_pop(state, 1);
            lua_getfield(state, index, "maxStraightPathPoints");
            if (!lua_isnil(state, -1))
            {
                agent.maxStraightPathPoints = Unsigned(state, -1, 65535, "maxStraightPathPoints");
            }
            lua_pop(state, 1);
            lua_getfield(state, index, "radius");
            if (!lua_isnil(state, -1))
            {
                agent.radius = Float(state, -1);
            }
            lua_pop(state, 1);
            lua_getfield(state, index, "height");
            if (!lua_isnil(state, -1))
            {
                agent.height = Float(state, -1);
            }
            lua_pop(state, 1);
            lua_getfield(state, index, "areaCosts");
            if (!lua_isnil(state, -1))
            {
                if (!lua_istable(state, -1))
                {
                    throw std::runtime_error("areaCosts must contain 16 numbers");
                }
                for (int areaIndex = 1; areaIndex <= static_cast<int>(AreaCount); ++areaIndex)
                {
                    lua_rawgeti(state, -1, areaIndex);
                    agent.areaCosts[static_cast<size_t>(areaIndex - 1)] = Float(state, -1);
                    lua_pop(state, 1);
                }
            }
            lua_pop(state, 1);
            return agent;
        }

        int SetDestination(lua_State* state)
        {
            BindingContext& context = Context(state);
            const entt::entity entity = context.readEntity(state, 1);
            const glm::vec3 destination = context.readVector(state, 2);
            const uint64_t requestId = context.navigation->SetDestination(*context.registry, entity, destination);
            if (requestId == 0 || requestId > static_cast<uint64_t>((std::numeric_limits<lua_Integer>::max)()))
            {
                throw std::runtime_error("Navigation request rejected; check TransformComponent and agent settings");
            }
            lua_pushinteger(state, static_cast<lua_Integer>(requestId));
            return 1;
        }

        int Cancel(lua_State* state)
        {
            BindingContext& context = Context(state);
            const entt::entity entity = context.readEntity(state, 1);
            const bool hadRequest = context.navigation->GetPath(entity) != nullptr;
            context.navigation->Cancel(entity);
            lua_pushboolean(state, hadRequest);
            return 1;
        }

        int SetFollowerMotion(lua_State* state)
        {
            BindingContext& context = Context(state);
            const entt::entity entity = context.readEntity(state, 1);
            const auto speed = static_cast<float>(luaL_checknumber(state, 2));
            const bool enabled = lua_toboolean(state, 3) != 0;
            auto* follower = context.registry->try_get<NavMeshFollowerComponent>(entity);
            if (!follower || !std::isfinite(speed) || speed <= 0.0f)
            {
                throw std::runtime_error("Nav.SetFollowerMotion requires a follower and a positive speed");
            }
            follower->speed = speed;
            follower->enabled = enabled;
            return 0;
        }

        int DisableAgent(lua_State* state)
        {
            BindingContext& context = Context(state);
            const entt::entity entity = context.readEntity(state, 1);
            context.navigation->Cancel(entity);
            if (auto* follower = context.registry->try_get<NavMeshFollowerComponent>(entity))
            {
                follower->enabled = false;
                follower->avoidAgents = false;
            }
            return 0;
        }

        int GetPathStatus(lua_State* state)
        {
            BindingContext& context = Context(state);
            const entt::entity entity = context.readEntity(state, 1);
            const PathResult* path = context.navigation->GetPath(entity);
            if (!path)
            {
                lua_pushnil(state);
                return 1;
            }
            lua_pushstring(state, StatusName(path->status));
            lua_pushinteger(state, static_cast<lua_Integer>(path->requestId));
            lua_pushlstring(state, path->error.data(), path->error.size());
            return 3;
        }

        int GetPath(lua_State* state)
        {
            BindingContext& context = Context(state);
            const entt::entity entity = context.readEntity(state, 1);
            const PathResult* path = context.navigation->GetPath(entity);
            if (!path)
            {
                lua_pushnil(state);
                return 1;
            }
            PushPath(state, context, *path);
            return 1;
        }

        int FindPath(lua_State* state)
        {
            BindingContext& context = Context(state);
            const glm::vec3 start = context.readVector(state, 1);
            const glm::vec3 goal = context.readVector(state, 2);
            const NavAgentComponent agent = ReadAgent(state, 3);
            const PathResult path = context.navigation->FindPath(start, goal, agent);
            PushPath(state, context, path);
            return 1;
        }

        int FindNearestPoint(lua_State* state)
        {
            BindingContext& context = Context(state);
            const glm::vec3 position = context.readVector(state, 1);
            const NavAgentComponent agent = ReadAgent(state, 2);
            const auto nearest = context.navigation->FindNearestPoint(position, agent);
            if (!nearest)
            {
                lua_pushnil(state);
                return 1;
            }
            context.writeVector(state, *nearest);
            return 1;
        }

        template<int (*Function)(lua_State*)>
        int Guard(lua_State* state)
        {
            try
            {
                return Function(state);
            }
            catch (const std::exception& error)
            {
                return luaL_error(state, "%s", error.what());
            }
        }

        void Function(lua_State* state, const char* name, lua_CFunction function)
        {
            lua_pushvalue(state, -2);
            lua_pushcclosure(state, function, 1);
            lua_setfield(state, -2, name);
        }
    }

    void Register(lua_State* state, int environmentIndex, NavigationSystem& navigation,
        entt::registry& registry, EntityReader readEntity, VectorReader readVector,
        VectorWriter writeVector, CallbackValidator requireCallback)
    {
        environmentIndex = lua_absindex(state, environmentIndex);
        auto* context = static_cast<BindingContext*>(lua_newuserdatauv(state, sizeof(BindingContext), 0));
        *context = BindingContext{ &navigation, &registry, readEntity, readVector, writeVector, requireCallback };
        lua_newtable(state);
        Function(state, "SetDestination", Guard<SetDestination>);
        Function(state, "Cancel", Guard<Cancel>);
        Function(state, "DisableAgent", Guard<DisableAgent>);
        Function(state, "SetFollowerMotion", Guard<SetFollowerMotion>);
        Function(state, "GetPathStatus", Guard<GetPathStatus>);
        Function(state, "GetPath", Guard<GetPath>);
        Function(state, "FindPath", Guard<FindPath>);
        Function(state, "FindNearestPoint", Guard<FindNearestPoint>);
        lua_setfield(state, environmentIndex, "Nav");
        lua_pop(state, 1);
    }
}
