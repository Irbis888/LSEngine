#pragma once

#include <filesystem>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <vector>

struct ProjectAsset
{
    std::filesystem::path file;
    std::string uid;
    std::string type;
    std::string name;
    std::string source;
};

class ProjectAssets
{
public:
    void Scan(const std::filesystem::path& root);
    std::filesystem::path Resolve(const std::filesystem::path& root, const std::string& reference,
        std::string_view expectedType = {}) const;
    const std::vector<ProjectAsset>& Entries() const
    {
        return mEntries;
    }

    static bool IsResource(const std::filesystem::path& file);
    static ProjectAsset Inspect(const std::filesystem::path& file);
    static std::string NewUID();

private:
    std::vector<ProjectAsset> mEntries;
    std::unordered_map<std::string, size_t> mByUID;
    std::unordered_set<std::string> mDuplicates;
};
