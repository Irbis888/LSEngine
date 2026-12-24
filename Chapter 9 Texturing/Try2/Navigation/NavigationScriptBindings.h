#pragma once

#include <entt/entt.hpp>
#include <glm/glm.hpp>

struct lua_State;

namespace Navigation
{
    class NavigationSystem;

    namespace ScriptBindings
    {
        using EntityReader = entt::entity (*)(lua_State* state, int index);
        using VectorReader = glm::vec3 (*)(lua_State* state, int index);
        using VectorWriter = void (*)(lua_State* state, glm::vec3 value);
        using CallbackValidator = void (*)(lua_State* state);

        void Register(lua_State* state, int environmentIndex, NavigationSystem& navigation,
            entt::registry& registry, EntityReader readEntity, VectorReader readVector,
            VectorWriter writeVector, CallbackValidator requireCallback);
    }
}
