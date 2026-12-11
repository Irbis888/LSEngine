#pragma once

#include <glm/glm.hpp>
#include <string>
#include <string_view>
#include <vector>

struct AnimationParameter
{
    std::string name;
    std::string type = "float";
    double defaultValue = 0.0;
};

struct AnimationCondition
{
    std::string parameter;
    std::string operation = "==";
    double value = 0.0;
};

struct AnimationBlendPoint
{
    glm::vec2 position{0.0f};
    std::string clip;
};

struct AnimationState
{
    int id = 0;
    std::string name;
    std::string clip;
    bool blendSpace = false;
    bool loop = true;
    bool lockUntilFinished = false;
    float speed = 1.0f;
    glm::vec2 position{0.0f};
    std::string longitudinal;
    std::string lateral;
    std::string phaseGroup;
    std::vector<AnimationBlendPoint> points;
};

struct AnimationTransition
{
    int from = 0;
    int to = 0;
    int priority = 0;
    float duration = 0.2f;
    bool onFinished = false;
    std::vector<AnimationCondition> conditions;
};

struct AnimationStateMachine
{
    static constexpr std::string_view ResourceType = "AnimationStateMachine";

    std::string name = "Animation State Machine";
    int initial = 0;
    std::vector<std::string> requiredBones;
    std::vector<AnimationParameter> parameters;
    std::vector<AnimationState> states;
    std::vector<AnimationTransition> transitions;

    const AnimationState* FindState(int id) const;
    size_t FindParameter(std::string_view name) const;
    void Validate() const;
};

std::vector<float> AnimationBlendWeights(const std::vector<AnimationBlendPoint>& points, glm::vec2 position);
