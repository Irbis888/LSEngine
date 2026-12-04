#pragma once

#include <cstdint>
#include <memory>
#include <span>
#include <string_view>
#include <unordered_map>
#include <glm/glm.hpp>

struct SkeletalAnimation;
struct Vertex;
struct aiMesh;
struct aiNode;
struct aiScene;

class SkeletalImport
{
public:
    explicit SkeletalImport(const aiScene& scene);
    void AddInfluences(const aiNode& node, const aiMesh& mesh, const glm::mat4& meshToScene, std::span<Vertex> vertices);
    std::shared_ptr<const SkeletalAnimation> Finish();

private:
    uint32_t FindNode(std::string_view name) const;

    std::shared_ptr<SkeletalAnimation> mAnimation;
    std::unordered_map<const aiNode*, uint32_t> mNodeIndices;
    std::unordered_multimap<std::string_view, uint32_t> mNodeNames;
};

