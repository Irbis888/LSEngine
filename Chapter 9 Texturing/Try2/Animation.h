#pragma once

#include <cstdint>
#include <limits>
#include <memory>
#include <string>
#include <vector>
#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>
#include "AnimationStateMachine.h"

template<class Value>
struct AnimationKey
{
    double time;
    Value value;
    bool step = false;
};

struct AnimationTrack
{
    std::vector<AnimationKey<glm::vec3>> translations;
    std::vector<AnimationKey<glm::quat>> rotations;
    std::vector<AnimationKey<glm::vec3>> scales;
};

struct AnimationClip
{
    std::string name;
    double duration = 0.0;
    std::vector<AnimationTrack> tracks;
};

struct SkeletonNode
{
    static constexpr uint32_t NoParent = (std::numeric_limits<uint32_t>::max)();

    std::string name;
    uint32_t parent = NoParent;
    glm::mat4 restLocal{1.0f};
    glm::vec3 restTranslation{0.0f};
    glm::quat restRotation{1.0f, 0.0f, 0.0f, 0.0f};
    glm::vec3 restScale{1.0f};
};

struct SkinBinding
{
    uint32_t node;
    glm::mat4 inverseBind;
};

struct SkinMatrix
{
    glm::mat4 transform{1.0f};
    glm::mat4 normal{1.0f};
};

struct AnimationLocalTransform
{
    glm::vec3 translation{0.0f};
    glm::quat rotation{1.0f, 0.0f, 0.0f, 0.0f};
    glm::vec3 scale{1.0f};
};

static_assert(sizeof(SkinMatrix) == 128);

struct SkeletalAnimation
{
    std::vector<SkeletonNode> nodes;
    std::vector<SkinBinding> bindings;
    std::vector<AnimationClip> clips;
    std::vector<SkinMatrix> bindPalette;

    const AnimationClip* FindClip(const std::string& name) const;
    void Evaluate(const AnimationClip* clip, double time, std::vector<glm::mat4>& globals,
        std::vector<SkinMatrix>& palette) const;
    void SampleLocal(const AnimationClip* clip, double time, std::vector<AnimationLocalTransform>& pose) const;
    void BuildPalette(const std::vector<AnimationLocalTransform>& pose,
        std::vector<glm::mat4>& globals, std::vector<SkinMatrix>& palette) const;
};

enum class AnimationPlayback
{
    Stopped,
    Playing,
    Paused,
    Finished
};

struct AnimationSettings
{
    std::string clip;
    bool playOnStart = true;
    bool loop = true;
    float speed = 1.0f;
    std::string graph;
    bool demoController = false;
};

struct AnimationClipWeight
{
    std::string name;
    float weight = 0.0f;
};

struct AnimationGraphInstance
{
    std::shared_ptr<const AnimationStateMachine> asset;
    std::vector<double> parameters;
    int current = 0;
    int previous = 0;
    double phase = 0.0;
    double previousPhase = 0.0;
    float elapsed = 0.0f;
    float duration = 0.0f;
    bool interrupted = false;
    bool finished = false;
    glm::vec2 blendInput{0.0f};
    glm::vec2 previousBlendInput{0.0f};
    std::vector<AnimationClipWeight> weights;
    std::vector<AnimationClipWeight> sourceWeights;
    std::vector<AnimationLocalTransform> pose;
    std::vector<AnimationLocalTransform> sourcePose;
    std::vector<AnimationLocalTransform> targetPose;
    std::vector<AnimationLocalTransform> scratch;
    std::string validation;
    std::string compatibilityError;
    std::string boundReference;
};

struct AnimationComponent
{
    AnimationSettings settings;
    double time = 0.0;
    AnimationPlayback playback = AnimationPlayback::Stopped;

    uint32_t poseMesh = 0;
    bool gameMode = false;
    bool dirty = true;
    std::vector<glm::mat4> globals;
    std::vector<SkinMatrix> palette;
    AnimationGraphInstance graph;
    std::string diagnostic;

    void Play();
    void Pause();
    void Stop();
    void Seek(double seconds);
    void SelectClip(const std::string& name);
    bool SetBool(std::string_view name, bool value);
    bool SetFloat(std::string_view name, float value);
    bool SetInt(std::string_view name, int value);
    bool Trigger(std::string_view name);
    std::string_view CurrentState() const;
    void SetGraphPreview(AnimationStateMachine preview);
    void ClearGraphPreview();
    std::shared_ptr<const AnimationStateMachine> GraphPreview() const;

private:
    bool SetParameter(std::string_view name, std::string_view type, double value);
    std::shared_ptr<const AnimationStateMachine> mGraphPreview;
    std::string mPreviewReference;
};

