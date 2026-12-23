#ifndef NOMINMAX
#define NOMINMAX
#endif

#include "SkeletalImport.h"
#include "ResourceManager.h"

#include <assimp/scene.h>
#include <algorithm>
#include <cmath>
#include <stdexcept>
#include <unordered_set>

namespace
{
    glm::mat4 ToGlm(const aiMatrix4x4& matrix)
    {
        return glm::mat4(
            matrix.a1, matrix.b1, matrix.c1, matrix.d1,
            matrix.a2, matrix.b2, matrix.c2, matrix.d2,
            matrix.a3, matrix.b3, matrix.c3, matrix.d3,
            matrix.a4, matrix.b4, matrix.c4, matrix.d4);
    }

    glm::vec3 ToGlm(const aiVector3D& vector)
    {
        return {vector.x, vector.y, vector.z};
    }

    glm::quat ToGlm(const aiQuaternion& rotation)
    {
        const glm::quat value(rotation.w, rotation.x, rotation.y, rotation.z);
        return glm::dot(value, value) > 0.0f ? glm::normalize(value) : glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
    }

    template<class Value, class AssimpKey>
    void ImportKeys(std::vector<AnimationKey<Value>>& target, const AssimpKey* keys, unsigned count,
        double ticksPerSecond, double& duration)
    {
        target.reserve(count);
        for (unsigned index = 0; index < count; ++index)
        {
            const auto& key = keys[index];
            const double seconds = key.mTime / ticksPerSecond;
            if (!std::isfinite(seconds))
            {
                throw std::runtime_error("Skeletal animation contains a nonfinite key time");
            }
            target.push_back({seconds, ToGlm(key.mValue), key.mInterpolation == aiAnimInterpolation_Step});
            duration = std::max(duration, seconds);
        }
        std::stable_sort(target.begin(), target.end(), [](const auto& left, const auto& right)
        {
            return left.time < right.time;
        });
    }
}

SkeletalImport::SkeletalImport(const aiScene& scene)
    : mAnimation(std::make_shared<SkeletalAnimation>())
{
    const auto visit = [&](auto&& recurse, const aiNode& source, uint32_t parent) -> void
    {
        const auto index = static_cast<uint32_t>(mAnimation->nodes.size());
        mNodeIndices.emplace(&source, index);
        mNodeNames.emplace(source.mName.C_Str(), index);

        SkeletonNode node;
        node.name = source.mName.C_Str();
        node.parent = parent;
        node.restLocal = ToGlm(source.mTransformation);
        aiVector3D scale;
        aiVector3D translation;
        aiQuaternion rotation;
        source.mTransformation.Decompose(scale, rotation, translation);
        node.restTranslation = ToGlm(translation);
        node.restRotation = ToGlm(rotation);
        node.restScale = ToGlm(scale);
        mAnimation->nodes.push_back(std::move(node));
        for (unsigned child = 0; child < source.mNumChildren; ++child)
        {
            recurse(recurse, *source.mChildren[child], index);
        }
    };
    visit(visit, *scene.mRootNode, SkeletonNode::NoParent);

    auto& clips = mAnimation->clips;
    clips.reserve(scene.mNumAnimations);
    std::unordered_set<std::string> names;
    for (unsigned index = 0; index < scene.mNumAnimations; ++index)
    {
        const auto& source = *scene.mAnimations[index];
        AnimationClip clip;
        clip.name = source.mName.length ? source.mName.C_Str() : "Animation " + std::to_string(index + 1);
        const std::string baseName = clip.name;
        for (unsigned suffix = 2; !names.insert(clip.name).second; ++suffix)
        {
            clip.name = baseName + " (" + std::to_string(suffix) + ")";
        }

        const double ticks = source.mTicksPerSecond > 0.0 ? source.mTicksPerSecond : 1.0;
        clip.duration = std::max(0.0, source.mDuration / ticks);
        clip.tracks.resize(mAnimation->nodes.size());
        for (unsigned channel = 0; channel < source.mNumChannels; ++channel)
        {
            const auto& keys = *source.mChannels[channel];
            uint32_t target = 0;
            try
            {
                target = FindNode(keys.mNodeName.C_Str());
            }
            catch (const std::exception& error)
            {
                throw std::runtime_error("Clip '" + clip.name + "', animation track: " + error.what());
            }
            auto& track = clip.tracks[target];
            ImportKeys(track.translations, keys.mPositionKeys, keys.mNumPositionKeys, ticks, clip.duration);
            ImportKeys(track.rotations, keys.mRotationKeys, keys.mNumRotationKeys, ticks, clip.duration);
            ImportKeys(track.scales, keys.mScalingKeys, keys.mNumScalingKeys, ticks, clip.duration);
        }
        clips.push_back(std::move(clip));
    }
}

uint32_t SkeletalImport::FindNode(std::string_view name) const
{
    const auto [first, end] = mNodeNames.equal_range(name);
    if (first == end || std::next(first) != end)
    {
        throw std::runtime_error("Missing or ambiguous skeletal node: " + std::string(name));
    }
    return first->second;
}

void SkeletalImport::AddInfluences(const aiNode& node, const aiMesh& mesh, const glm::mat4& meshToScene,
    std::span<Vertex> vertices)
{
    // Geometry is baked into scene space by the mesh importer. Undo this bake before
    // applying the Assimp offset, which maps the original mesh coordinates to joint space.
    const glm::mat4 sceneToMesh = glm::inverse(meshToScene);
    auto& bindings = mAnimation->bindings;
    for (unsigned boneIndex = 0; boneIndex < mesh.mNumBones; ++boneIndex)
    {
        const aiBone& bone = *mesh.mBones[boneIndex];
        const uint32_t joint = bone.mNode ? mNodeIndices.at(bone.mNode) : FindNode(bone.mName.C_Str());
        const auto binding = static_cast<uint32_t>(bindings.size());
        bindings.push_back({joint, ToGlm(bone.mOffsetMatrix) * sceneToMesh});
        for (unsigned weightIndex = 0; weightIndex < bone.mNumWeights; ++weightIndex)
        {
            const auto& influence = bone.mWeights[weightIndex];
            if (influence.mVertexId >= vertices.size())
            {
                throw std::runtime_error("Skeletal mesh references a vertex outside the submesh");
            }
            float weight = influence.mWeight;
            if (weight <= 0.0f || !std::isfinite(weight))
            {
                continue;
            }

            auto& vertex = vertices[influence.mVertexId];
            uint32_t jointIndex = binding;
            for (int slot = 0; slot < vertex.JointWeights.length(); ++slot)
            {
                if (weight > vertex.JointWeights[slot])
                {
                    std::swap(weight, vertex.JointWeights[slot]);
                    std::swap(jointIndex, vertex.JointIndices[slot]);
                }
            }
        }
    }

    std::optional<uint32_t> rigidBinding;
    for (auto& vertex : vertices)
    {
        const float total = glm::dot(vertex.JointWeights, glm::vec4(1.0f));
        if (total > 0.0f)
        {
            vertex.JointWeights /= total;
        }
        else
        {
            if (!rigidBinding)
            {
                rigidBinding = static_cast<uint32_t>(bindings.size());
                bindings.push_back({mNodeIndices.at(&node), sceneToMesh});
            }
            vertex.JointIndices.x = *rigidBinding;
            vertex.JointWeights.x = 1.0f;
        }
    }
}

std::shared_ptr<const SkeletalAnimation> SkeletalImport::Finish()
{
    std::vector<glm::mat4> globals;
    mAnimation->Evaluate(nullptr, 0.0, globals, mAnimation->bindPalette);
    return std::move(mAnimation);
}

