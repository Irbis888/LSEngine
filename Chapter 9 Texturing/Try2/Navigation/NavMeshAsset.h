#pragma once

#include "RecastBuilder.h"

#include <filesystem>
#include <string>
#include <vector>

namespace Navigation
{
    constexpr uint32_t NavMeshAssetVersion = 1;

    struct NavMeshAssetData
    {
        NavMeshRegionComponent settings;
        NavigationMeshParameters meshParameters;
        uint64_t geometryFingerprint = 0;
        std::vector<NavigationTileData> tiles;
    };

    class NavMeshAsset
    {
    public:
        static bool Save(const std::filesystem::path& file, const NavMeshAssetData& asset, std::string& error);
        static bool Load(const std::filesystem::path& file, NavMeshAssetData& asset, std::string& error);
    };
}
