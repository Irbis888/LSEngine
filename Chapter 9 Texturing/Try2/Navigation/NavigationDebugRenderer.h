#pragma once

#include "Commons.h"
#include "NavigationTypes.h"

#include <entt/entt.hpp>
#include <vector>

class dtNavMesh;
class ResourceManager;

namespace Navigation
{
    struct NavigationDebugOptions
    {
        bool enabled = false;
        bool showPolygons = true;
        bool showTileBounds = true;
        bool showSources = true;
        bool showCorridor = true;
        bool showPath = true;
        bool showProjectionErrors = true;
    };

    struct NavigationDebugGeometry
    {
        std::vector<DebugVertex> lines;
        std::vector<DebugVertex> triangles;
    };

    class NavigationDebugRenderer
    {
    public:
        static void AppendNavMesh(const dtNavMesh& mesh, NavigationDebugGeometry& geometry,
            const NavigationDebugOptions& options);
        static void AppendSources(const entt::registry& registry, ResourceManager& resources,
            NavigationDebugGeometry& geometry);
        static void AppendPath(const PathResult& path, NavigationDebugGeometry& geometry,
            const NavigationDebugOptions& options);
    };
}
