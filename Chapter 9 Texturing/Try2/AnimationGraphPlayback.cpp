#include "AnimationSystem.h"
#include <algorithm>
#include <cmath>

namespace
{
    glm::quat ShortMix(const glm::quat& from, const glm::quat& to, float weight)
    {
        const glm::quat nearest = glm::dot(from, to) < 0.0f ? -to : to;
        return glm::normalize(from * (1.0f - weight) + nearest * weight);
    }

    void MixPose(std::vector<AnimationLocalTransform>& pose,
        const std::vector<AnimationLocalTransform>& target, float weight)
    {
        if (weight <= 0.0f)
        {
            return;
        }
        for (size_t index = 0; index < pose.size(); ++index)
        {
            auto& current = pose[index];
            current.translation = glm::mix(current.translation, target[index].translation, weight);
            current.rotation = ShortMix(current.rotation, target[index].rotation, weight);
            current.scale = glm::mix(current.scale, target[index].scale, weight);
        }
    }

    bool Matches(const AnimationCondition& condition, double value)
    {
        if (condition.operation == "==")
        {
            return value == condition.value;
        }
        if (condition.operation == "!=")
        {
            return value != condition.value;
        }
        if (condition.operation == "<")
        {
            return value < condition.value;
        }
        if (condition.operation == "<=")
        {
            return value <= condition.value;
        }
        if (condition.operation == ">")
        {
            return value > condition.value;
        }
        return value >= condition.value;
    }

    const AnimationTransition* NextTransition(const AnimationGraphInstance& player)
    {
        const auto& graph = *player.asset;
        const auto* state = graph.FindState(player.current);
        const AnimationTransition* result = nullptr;
        for (const auto& edge : graph.transitions)
        {
            if ((edge.from != 0 && edge.from != player.current) || edge.to == player.current ||
                (edge.from == 0 && state->lockUntilFinished && !player.finished) ||
                (edge.onFinished && !player.finished) ||
                (result && result->priority >= edge.priority))
            {
                continue;
            }
            const bool conditionsMatch = std::all_of(edge.conditions.begin(), edge.conditions.end(),
                [&](const AnimationCondition& condition)
                {
                    return Matches(condition, player.parameters[graph.FindParameter(condition.parameter)]);
                });
            if (conditionsMatch)
            {
                result = &edge;
            }
        }
        return result;
    }

    glm::vec2 BlendInput(const AnimationGraphInstance& player, const AnimationState& state)
    {
        if (!state.blendSpace)
        {
            return {};
        }
        return {
            static_cast<float>(player.parameters[player.asset->FindParameter(state.longitudinal)]),
            static_cast<float>(player.parameters[player.asset->FindParameter(state.lateral)])
        };
    }

    double SampleState(const AnimationState& state, glm::vec2 input, const SkeletalAnimation& skeleton,
        double seconds, double& phase, std::vector<AnimationLocalTransform>& pose,
        std::vector<AnimationLocalTransform>& scratch, std::vector<AnimationClipWeight>* debugWeights)
    {
        const auto weights = state.blendSpace ? AnimationBlendWeights(state.points, input) : std::vector<float>{1.0f};
        const auto clipAt = [&](size_t index)
        {
            const auto& name = state.blendSpace ? state.points[index].clip : state.clip;
            return name.empty() ? nullptr : skeleton.FindClip(name);
        };
        double duration = 0.0;
        for (size_t index = 0; index < weights.size(); ++index)
        {
            const auto* clip = clipAt(index);
            duration += weights[index] * (clip ? clip->duration : 0.0);
        }
        if (duration > 0.0)
        {
            phase += seconds * state.speed / duration;
            phase = state.loop ? std::fmod(phase, 1.0) : (std::min)(phase, 1.0);
        }
        else
        {
            phase = state.loop ? 0.0 : 1.0;
        }

        if (debugWeights)
        {
            debugWeights->clear();
        }
        float accumulated = 0.0f;
        for (size_t index = 0; index < weights.size(); ++index)
        {
            const float weight = weights[index];
            if (weight <= 0.0f)
            {
                continue;
            }
            const auto* clip = clipAt(index);
            if (debugWeights)
            {
                const auto& name = state.blendSpace ? state.points[index].clip : state.clip;
                debugWeights->push_back({name, weight});
            }
            if (accumulated == 0.0f)
            {
                skeleton.SampleLocal(clip, clip ? phase * clip->duration : 0.0, pose);
            }
            else
            {
                skeleton.SampleLocal(clip, clip ? phase * clip->duration : 0.0, scratch);
                MixPose(pose, scratch, weight / (accumulated + weight));
            }
            accumulated += weight;
        }
        return duration;
    }
}

bool AnimationComponent::SetParameter(std::string_view name, std::string_view type, double value)
{
    if (!graph.asset || !std::isfinite(value))
    {
        return false;
    }
    const auto index = graph.asset->FindParameter(name);
    if (index >= graph.parameters.size() || graph.asset->parameters[index].type != type)
    {
        return false;
    }
    graph.parameters[index] = value;
    return true;
}

bool AnimationComponent::SetBool(std::string_view name, bool value)
{
    return SetParameter(name, "bool", value);
}

bool AnimationComponent::SetFloat(std::string_view name, float value)
{
    return SetParameter(name, "float", value);
}

bool AnimationComponent::SetInt(std::string_view name, int value)
{
    return SetParameter(name, "int", value);
}

bool AnimationComponent::Trigger(std::string_view name)
{
    return SetParameter(name, "trigger", 1.0);
}

std::string_view AnimationComponent::CurrentState() const
{
    const auto* state = graph.asset ? graph.asset->FindState(graph.current) : nullptr;
    return state ? std::string_view(state->name) : std::string_view{};
}

void UpdateAnimationGraph(AnimationComponent& component, const SkeletalAnimation& skeleton, double elapsed)
{
    auto& player = component.graph;
    const auto& graph = *player.asset;
    const auto* state = graph.FindState(player.current);
    const bool playing = component.playback == AnimationPlayback::Playing;
    const double seconds = playing && std::isfinite(component.settings.speed) ?
        elapsed * (std::max)(component.settings.speed, 0.0f) : 0.0;
    bool started = false;
    if (playing && !player.pose.empty())
    {
        // Higher priority wins. Ties use resource order. Triggers expire after this tick,
        // including triggers that lost priority or arrived during an uninterruptible action.
        if (const auto* edge = NextTransition(player))
        {
            const auto* target = graph.FindState(edge->to);
            const bool matchingPhase = !state->phaseGroup.empty() && target->phaseGroup == state->phaseGroup;
            player.interrupted = player.duration > 0.0f;
            if (player.interrupted)
            {
                player.sourcePose = player.pose;
                const float progress = player.elapsed / player.duration;
                for (auto& clip : player.sourceWeights)
                {
                    clip.weight *= 1.0f - progress;
                }
                for (auto clip : player.weights)
                {
                    clip.weight *= progress;
                    const auto previous = std::find_if(player.sourceWeights.begin(), player.sourceWeights.end(),
                        [&](const AnimationClipWeight& contribution) { return contribution.name == clip.name; });
                    if (previous == player.sourceWeights.end())
                    {
                        player.sourceWeights.push_back(std::move(clip));
                    }
                    else
                    {
                        previous->weight += clip.weight;
                    }
                }
                std::erase_if(player.sourceWeights, [](const auto& clip) { return clip.weight <= 0.0f; });
            }
            else
            {
                player.sourceWeights = player.weights;
            }
            player.previous = edge->duration > 0.0f ? player.current : 0;
            player.previousPhase = player.phase;
            player.previousBlendInput = player.blendInput;
            player.current = edge->to;
            player.phase = matchingPhase ? player.phase : 0.0;
            player.elapsed = 0.0f;
            player.duration = edge->duration;
            player.finished = false;
            state = target;
            started = true;
        }
        for (size_t index = 0; index < graph.parameters.size(); ++index)
        {
            if (graph.parameters[index].type == "trigger")
            {
                player.parameters[index] = 0.0;
            }
        }
    }

    if (!playing && !component.dirty && !player.pose.empty())
    {
        return;
    }
    const double step = started ? 0.0 : seconds;
    player.blendInput = BlendInput(player, *state);
    const double duration = SampleState(*state, player.blendInput, skeleton, step, player.phase,
        player.targetPose, player.scratch, &player.weights);
    player.finished = !state->loop && player.phase >= 1.0;
    component.time = player.phase * duration;
    if (player.duration > 0.0f)
    {
        // Cross-fades run on the playback clock, and pause with the instance.
        player.elapsed += static_cast<float>(step);
        if (player.elapsed < player.duration)
        {
            if (!player.interrupted)
            {
                const auto* previous = graph.FindState(player.previous);
                SampleState(*previous, player.previousBlendInput, skeleton, step, player.previousPhase,
                    player.sourcePose, player.scratch, &player.sourceWeights);
            }
            player.pose = player.sourcePose;
            MixPose(player.pose, player.targetPose, player.elapsed / player.duration);
        }
        else
        {
            player.duration = 0.0f;
            player.previous = 0;
            player.interrupted = false;
            player.sourceWeights.clear();
        }
    }
    if (player.duration == 0.0f)
    {
        player.pose = player.targetPose;
    }
    skeleton.BuildPalette(player.pose, component.globals, component.palette);
    component.dirty = false;
}
