#pragma once

#include "NavigationGeometry.h"

#include <array>
#include <atomic>
#include <cstdint>
#include <string>
#include <vector>

namespace Navigation
{
    struct NavigationMeshParameters
    {
        std::array<float, 3> origin = { 0.0f, 0.0f, 0.0f };
        float tileWidth = 0.0f;
        float tileHeight = 0.0f;
        uint32_t maxTiles = 0;
        uint32_t maxPolygons = 4096;
    };

    struct NavigationTileData
    {
        int32_t x = 0;
        int32_t z = 0;
        uint64_t reference = 0;
        std::vector<uint8_t> data;
    };

    struct TileBuildResult
    {
        int32_t x = 0;
        int32_t z = 0;
        uint64_t sceneGeneration = 0;
        uint64_t revision = 0;
        bool cancelled = false;
        std::vector<uint8_t> data;
        std::string error;
    };

    struct TileGrid
    {
        int32_t x = 0;
        int32_t z = 0;
    };

    TileGrid CalculateTileGrid(const NavMeshRegionComponent& settings);
    NavigationMeshParameters CalculateMeshParameters(const NavMeshRegionComponent& settings);

    // Self-contained CPU work. No ECS, resources, GPU, or shared Detour objects are touched.
    TileBuildResult BuildTile(const NavigationGeometrySnapshot& snapshot,
        const NavMeshRegionComponent& settings, int32_t tileX, int32_t tileZ,
        uint64_t sceneGeneration, const std::atomic_bool* cancellation = nullptr);
}
