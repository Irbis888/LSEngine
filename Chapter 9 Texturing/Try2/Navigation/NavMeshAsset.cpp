#include "NavMeshAsset.h"

#include <Windows.h>

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <chrono>
#include <cstring>
#include <fstream>
#include <limits>
#include <stdexcept>
#include <system_error>
#include <unordered_set>

namespace Navigation
{
    namespace
    {
        constexpr std::array<char, 8> Magic = { 'L', 'S', 'N', 'A', 'V', 'M', '1', '\0' };
        constexpr uint64_t MaximumFileBytes = 512ull * 1024ull * 1024ull;
        constexpr uint32_t MaximumTileBytes = 64u * 1024u * 1024u;

        void WriteUInt16(std::ostream& output, uint16_t value)
        {
            const std::array<char, 2> bytes = {
                static_cast<char>(value & 0xffu),
                static_cast<char>((value >> 8) & 0xffu)
            };
            output.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
        }

        void WriteUInt32(std::ostream& output, uint32_t value)
        {
            const std::array<char, 4> bytes = {
                static_cast<char>(value & 0xffu),
                static_cast<char>((value >> 8) & 0xffu),
                static_cast<char>((value >> 16) & 0xffu),
                static_cast<char>((value >> 24) & 0xffu)
            };
            output.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
        }

        void WriteUInt64(std::ostream& output, uint64_t value)
        {
            WriteUInt32(output, static_cast<uint32_t>(value & 0xffffffffull));
            WriteUInt32(output, static_cast<uint32_t>(value >> 32));
        }

        void WriteFloat(std::ostream& output, float value)
        {
            WriteUInt32(output, std::bit_cast<uint32_t>(value));
        }

        void WriteString(std::ostream& output, const std::string& value)
        {
            if (value.size() > 4096)
            {
                throw std::runtime_error("Navigation asset string exceeds 4096 bytes");
            }
            WriteUInt32(output, static_cast<uint32_t>(value.size()));
            output.write(value.data(), static_cast<std::streamsize>(value.size()));
        }

        uint16_t ReadUInt16(std::istream& input)
        {
            std::array<unsigned char, 2> bytes{};
            input.read(reinterpret_cast<char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
            if (!input)
            {
                throw std::runtime_error("Truncated navigation asset");
            }
            return static_cast<uint16_t>(bytes[0]) | static_cast<uint16_t>(bytes[1] << 8);
        }

        uint32_t ReadUInt32(std::istream& input)
        {
            std::array<unsigned char, 4> bytes{};
            input.read(reinterpret_cast<char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
            if (!input)
            {
                throw std::runtime_error("Truncated navigation asset");
            }
            return static_cast<uint32_t>(bytes[0]) | (static_cast<uint32_t>(bytes[1]) << 8) |
                (static_cast<uint32_t>(bytes[2]) << 16) | (static_cast<uint32_t>(bytes[3]) << 24);
        }

        uint64_t ReadUInt64(std::istream& input)
        {
            const uint64_t low = ReadUInt32(input);
            const uint64_t high = ReadUInt32(input);
            return low | (high << 32);
        }

        float ReadFloat(std::istream& input)
        {
            return std::bit_cast<float>(ReadUInt32(input));
        }

        std::string ReadString(std::istream& input)
        {
            const uint32_t size = ReadUInt32(input);
            if (size > 4096)
            {
                throw std::runtime_error("Navigation asset string exceeds 4096 bytes");
            }
            std::string value(size, '\0');
            input.read(value.data(), static_cast<std::streamsize>(size));
            if (!input)
            {
                throw std::runtime_error("Truncated navigation asset string");
            }
            return value;
        }

        void WriteVector(std::ostream& output, glm::vec3 value)
        {
            WriteFloat(output, value.x);
            WriteFloat(output, value.y);
            WriteFloat(output, value.z);
        }

        glm::vec3 ReadVector(std::istream& input)
        {
            return glm::vec3(ReadFloat(input), ReadFloat(input), ReadFloat(input));
        }

        void WriteSettings(std::ostream& output, const NavMeshRegionComponent& settings)
        {
            WriteVector(output, settings.boundsMin);
            WriteVector(output, settings.boundsMax);
            WriteFloat(output, settings.cellSize);
            WriteFloat(output, settings.cellHeight);
            WriteUInt32(output, settings.tileSize);
            WriteFloat(output, settings.agentRadius);
            WriteFloat(output, settings.agentHeight);
            WriteFloat(output, settings.agentMaxClimb);
            WriteFloat(output, settings.agentMaxSlope);
            WriteFloat(output, settings.regionMinSize);
            WriteFloat(output, settings.regionMergeSize);
            WriteFloat(output, settings.edgeMaxLength);
            WriteFloat(output, settings.edgeMaxError);
            WriteUInt32(output, settings.verticesPerPolygon);
            WriteFloat(output, settings.detailSampleDistance);
            WriteFloat(output, settings.detailSampleMaxError);
            WriteUInt32(output, settings.queryNodePoolSize);
            WriteString(output, settings.assetPath);
            for (const float cost : settings.areaCosts)
            {
                WriteFloat(output, cost);
            }
            WriteUInt64(output, settings.revision);
        }

        NavMeshRegionComponent ReadSettings(std::istream& input)
        {
            NavMeshRegionComponent settings;
            settings.boundsMin = ReadVector(input);
            settings.boundsMax = ReadVector(input);
            settings.cellSize = ReadFloat(input);
            settings.cellHeight = ReadFloat(input);
            settings.tileSize = ReadUInt32(input);
            settings.agentRadius = ReadFloat(input);
            settings.agentHeight = ReadFloat(input);
            settings.agentMaxClimb = ReadFloat(input);
            settings.agentMaxSlope = ReadFloat(input);
            settings.regionMinSize = ReadFloat(input);
            settings.regionMergeSize = ReadFloat(input);
            settings.edgeMaxLength = ReadFloat(input);
            settings.edgeMaxError = ReadFloat(input);
            settings.verticesPerPolygon = ReadUInt32(input);
            settings.detailSampleDistance = ReadFloat(input);
            settings.detailSampleMaxError = ReadFloat(input);
            settings.queryNodePoolSize = ReadUInt32(input);
            settings.assetPath = ReadString(input);
            for (float& cost : settings.areaCosts)
            {
                cost = ReadFloat(input);
            }
            settings.revision = ReadUInt64(input);
            return settings;
        }

        void WriteMeshParameters(std::ostream& output, const NavigationMeshParameters& parameters)
        {
            for (const float value : parameters.origin)
            {
                WriteFloat(output, value);
            }
            WriteFloat(output, parameters.tileWidth);
            WriteFloat(output, parameters.tileHeight);
            WriteUInt32(output, parameters.maxTiles);
            WriteUInt32(output, parameters.maxPolygons);
        }

        NavigationMeshParameters ReadMeshParameters(std::istream& input)
        {
            NavigationMeshParameters parameters;
            for (float& value : parameters.origin)
            {
                value = ReadFloat(input);
            }
            parameters.tileWidth = ReadFloat(input);
            parameters.tileHeight = ReadFloat(input);
            parameters.maxTiles = ReadUInt32(input);
            parameters.maxPolygons = ReadUInt32(input);
            return parameters;
        }

        uint32_t Checksum(const std::vector<uint8_t>& data)
        {
            uint32_t crc = 0xffffffffu;
            for (const uint8_t byte : data)
            {
                crc ^= byte;
                for (int bit = 0; bit < 8; ++bit)
                {
                    crc = (crc >> 1) ^ (0xedb88320u & static_cast<uint32_t>(-static_cast<int32_t>(crc & 1u)));
                }
            }
            return ~crc;
        }

        bool NearlyEqual(float left, float right)
        {
            return std::abs(left - right) <= 0.0001f * (std::max)({ 1.0f, std::abs(left), std::abs(right) });
        }

        void ValidateAsset(const NavMeshAssetData& asset)
        {
            std::string validationError;
            if (!Validate(asset.settings, validationError))
            {
                throw std::runtime_error(validationError);
            }
            const NavigationMeshParameters expected = CalculateMeshParameters(asset.settings);
            const TileGrid grid = CalculateTileGrid(asset.settings);
            if (asset.meshParameters.maxTiles != expected.maxTiles || asset.meshParameters.maxPolygons != 4096 ||
                !NearlyEqual(asset.meshParameters.tileWidth, expected.tileWidth) ||
                !NearlyEqual(asset.meshParameters.tileHeight, expected.tileHeight))
            {
                throw std::runtime_error("Navigation asset mesh parameters do not match its settings");
            }
            for (size_t index = 0; index < asset.meshParameters.origin.size(); ++index)
            {
                if (!NearlyEqual(asset.meshParameters.origin[index], expected.origin[index]))
                {
                    throw std::runtime_error("Navigation asset origin does not match its settings");
                }
            }
            if (asset.tiles.empty() || asset.tiles.size() > expected.maxTiles)
            {
                throw std::runtime_error("Navigation asset tile count is invalid");
            }
            std::unordered_set<uint64_t> coordinates;
            for (const auto& tile : asset.tiles)
            {
                if (tile.x < 0 || tile.z < 0 || tile.x >= grid.x || tile.z >= grid.z || tile.data.empty() ||
                    tile.data.size() > MaximumTileBytes)
                {
                    throw std::runtime_error("Navigation asset contains an invalid tile");
                }
                const uint64_t key = (static_cast<uint64_t>(static_cast<uint32_t>(tile.x)) << 32) |
                    static_cast<uint32_t>(tile.z);
                if (!coordinates.insert(key).second)
                {
                    throw std::runtime_error("Navigation asset contains a duplicate tile");
                }
            }
        }
    }

    bool NavMeshAsset::Save(const std::filesystem::path& file, const NavMeshAssetData& asset, std::string& error)
    {
        error.clear();
        std::filesystem::path temporary;
        try
        {
            ValidateAsset(asset);
            if (!file.parent_path().empty())
            {
                std::filesystem::create_directories(file.parent_path());
            }
            temporary = file;
            temporary += ".tmp-" + std::to_string(GetCurrentProcessId()) + "-" +
                std::to_string(std::chrono::steady_clock::now().time_since_epoch().count());
            std::ofstream output(temporary, std::ios::binary | std::ios::trunc);
            output.exceptions(std::ios::badbit | std::ios::failbit);
            output.write(Magic.data(), static_cast<std::streamsize>(Magic.size()));
            WriteUInt32(output, NavMeshAssetVersion);
            WriteUInt32(output, CoordinateVersion);
            WriteString(output, UpstreamCommit);
            WriteSettings(output, asset.settings);
            WriteUInt64(output, asset.geometryFingerprint);
            WriteMeshParameters(output, asset.meshParameters);
            WriteUInt32(output, static_cast<uint32_t>(asset.tiles.size()));
            for (const auto& tile : asset.tiles)
            {
                WriteUInt32(output, static_cast<uint32_t>(tile.x));
                WriteUInt32(output, static_cast<uint32_t>(tile.z));
                WriteUInt64(output, tile.reference);
                WriteUInt32(output, static_cast<uint32_t>(tile.data.size()));
                WriteUInt32(output, Checksum(tile.data));
                output.write(reinterpret_cast<const char*>(tile.data.data()),
                    static_cast<std::streamsize>(tile.data.size()));
            }
            output.close();
            if (!MoveFileExW(temporary.c_str(), file.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
            {
                throw std::system_error(GetLastError(), std::system_category(), "Cannot replace navigation asset");
            }
            return true;
        }
        catch (const std::exception& exception)
        {
            error = exception.what();
            if (!temporary.empty())
            {
                std::error_code ignored;
                std::filesystem::remove(temporary, ignored);
            }
            return false;
        }
    }

    bool NavMeshAsset::Load(const std::filesystem::path& file, NavMeshAssetData& asset, std::string& error)
    {
        error.clear();
        try
        {
            const uint64_t fileBytes = std::filesystem::file_size(file);
            if (fileBytes < Magic.size() + 16 || fileBytes > MaximumFileBytes)
            {
                throw std::runtime_error("Navigation asset file size is invalid");
            }
            std::ifstream input(file, std::ios::binary);
            input.exceptions(std::ios::badbit);
            std::array<char, Magic.size()> magic{};
            input.read(magic.data(), static_cast<std::streamsize>(magic.size()));
            if (!input || magic != Magic)
            {
                throw std::runtime_error("Navigation asset magic is invalid");
            }
            if (ReadUInt32(input) != NavMeshAssetVersion)
            {
                throw std::runtime_error("Navigation asset version is unsupported");
            }
            if (ReadUInt32(input) != CoordinateVersion)
            {
                throw std::runtime_error("Navigation asset coordinate version is unsupported");
            }
            if (ReadString(input) != UpstreamCommit)
            {
                throw std::runtime_error("Navigation asset upstream commit is unsupported");
            }
            NavMeshAssetData parsed;
            parsed.settings = ReadSettings(input);
            parsed.geometryFingerprint = ReadUInt64(input);
            parsed.meshParameters = ReadMeshParameters(input);
            const uint32_t tileCount = ReadUInt32(input);
            if (tileCount == 0 || tileCount > parsed.meshParameters.maxTiles || tileCount > 65536)
            {
                throw std::runtime_error("Navigation asset tile count is invalid");
            }
            parsed.tiles.reserve(tileCount);
            for (uint32_t index = 0; index < tileCount; ++index)
            {
                NavigationTileData tile;
                tile.x = static_cast<int32_t>(ReadUInt32(input));
                tile.z = static_cast<int32_t>(ReadUInt32(input));
                tile.reference = ReadUInt64(input);
                const uint32_t dataSize = ReadUInt32(input);
                const uint32_t expectedChecksum = ReadUInt32(input);
                if (dataSize == 0 || dataSize > MaximumTileBytes)
                {
                    throw std::runtime_error("Navigation asset tile size is invalid");
                }
                tile.data.resize(dataSize);
                input.read(reinterpret_cast<char*>(tile.data.data()), static_cast<std::streamsize>(dataSize));
                if (!input)
                {
                    throw std::runtime_error("Truncated navigation asset tile payload");
                }
                if (Checksum(tile.data) != expectedChecksum)
                {
                    throw std::runtime_error("Navigation asset tile checksum mismatch");
                }
                parsed.tiles.push_back(std::move(tile));
            }
            if (input.peek() != std::char_traits<char>::eof())
            {
                throw std::runtime_error("Navigation asset has trailing data");
            }
            ValidateAsset(parsed);
            asset = std::move(parsed);
            return true;
        }
        catch (const std::exception& exception)
        {
            error = exception.what();
            return false;
        }
    }
}
