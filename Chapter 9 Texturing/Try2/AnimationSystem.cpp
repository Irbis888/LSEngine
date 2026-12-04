#ifndef NOMINMAX
#define NOMINMAX
#endif

#include "AnimationSystem.h"
#include "JobSystem.h"
#include "ResourceManager.h"

#include <algorithm>
#include <cmath>

namespace
{
    template<class Value, class Interpolate>
    Value Sample(const std::vector<AnimationKey<Value>>& keys, double time,
        const Value& restValue, Interpolate interpolate)
    {
        if (keys.empty())
        {
            return restValue;
        }
        const auto next = std::upper_bound(keys.begin(), keys.end(), time,
            [](double seconds, const auto& key) { return seconds < key.time; });
        if (next == keys.begin())
        {
            return next->value;
        }
        const auto& previous = *(next - 1);
        if (next == keys.end() || previous.step)
        {
            return previous.value;
        }
        const float amount = static_cast<float>((time - previous.time) / (next->time - previous.time));
        return interpolate(previous.value, next->value, amount);
    }

    glm::vec3 InterpolateVector(const glm::vec3& from, const glm::vec3& to, float amount)
    {
        return glm::mix(from, to, amount);
    }

    glm::quat InterpolateRotation(const glm::quat& from, const glm::quat& to, float amount)
    {
        const glm::quat nearest = glm::dot(from, to) < 0.0f ? -to : to;
        return glm::normalize(glm::slerp(from, nearest, amount));
    }

    void Advance(AnimationComponent& component, const AnimationClip& clip, double elapsed)
    {
        const double speed = component.settings.speed;
        if (component.playback != AnimationPlayback::Playing || elapsed <= 0.0 ||
            !std::isfinite(speed) || speed <= 0.0)
        {
            return;
        }

        const double next = component.time + elapsed * speed;
        if (component.settings.loop && clip.duration > 0.0)
        {
            component.time = std::fmod(next, clip.duration);
        }
        else
        {
            component.time = std::min(next, clip.duration);
            if (next >= clip.duration)
            {
                component.playback = AnimationPlayback::Finished;
            }
        }
        component.dirty = true;
    }
}

const AnimationClip* SkeletalAnimation::FindClip(const std::string& name) const
{
    if (name.empty())
    {
        return clips.empty() ? nullptr : &clips.front();
    }
    const auto found = std::find_if(clips.begin(), clips.end(), [&](const AnimationClip& clip)
    {
        return clip.name == name;
    });
    return found == clips.end() ? nullptr : &*found;
}

void SkeletalAnimation::Evaluate(const AnimationClip* clip, double time, std::vector<glm::mat4>& globals,
    std::vector<SkinMatrix>& palette) const
{
    globals.resize(nodes.size());
    for (size_t index = 0; index < nodes.size(); ++index)
    {
        const auto& node = nodes[index];
        glm::mat4 local = node.restLocal;
        if (clip)
        {
            const auto& track = clip->tracks[index];
            if (!track.translations.empty() || !track.rotations.empty() || !track.scales.empty())
            {
                const auto translation = Sample(track.translations, time, node.restTranslation, InterpolateVector);
                const auto rotation = Sample(track.rotations, time, node.restRotation, InterpolateRotation);
                const auto scale = Sample(track.scales, time, node.restScale, InterpolateVector);
                local = glm::translate(glm::mat4(1.0f), translation) * glm::mat4_cast(rotation);
                local = glm::scale(local, scale);
            }
        }
        globals[index] = node.parent == SkeletonNode::NoParent ? local : globals[node.parent] * local;
    }

    palette.resize(bindings.size());
    for (size_t index = 0; index < bindings.size(); ++index)
    {
        const auto& binding = bindings[index];
        auto& matrix = palette[index];
        matrix.transform = globals[binding.node] * binding.inverseBind;
        const glm::mat3 linear(matrix.transform);
        const float determinant = glm::determinant(linear);
        matrix.normal = std::isfinite(determinant) && std::abs(determinant) > 1e-12f
            ? glm::mat4(glm::transpose(glm::inverse(linear))) : glm::mat4(1.0f);
    }
}

void AnimationComponent::Play()
{
    if (playback == AnimationPlayback::Finished)
    {
        Seek(0.0);
    }
    playback = AnimationPlayback::Playing;
}

void AnimationComponent::Pause()
{
    playback = AnimationPlayback::Paused;
}

void AnimationComponent::Stop()
{
    playback = AnimationPlayback::Stopped;
    Seek(0.0);
}

void AnimationComponent::Seek(double seconds)
{
    time = std::isfinite(seconds) ? std::max(0.0, seconds) : 0.0;
    dirty = true;
}

void AnimationComponent::SelectClip(const std::string& name)
{
    settings.clip = name;
    Seek(0.0);
    Play();
}

AnimationSystem::AnimationSystem(ResourceManager& resources, JobSystem& jobs)
    : mResources(resources), mJobs(jobs)
{
}

void AnimationSystem::Update(entt::registry& registry, float deltaTime, bool gameMode)
{
    ZoneScoped;
    mEvaluations.clear();
    auto view = registry.view<AnimationComponent>();
    for (const auto entity : view)
    {
        auto& player = view.get<AnimationComponent>(entity);
        const auto* mesh = registry.try_get<MeshComponent>(entity);
        const MeshID meshID = mesh ? mesh->meshID : 0;
        if (player.poseMesh != meshID || player.gameMode != gameMode)
        {
            const bool firstMesh = player.poseMesh == 0;
            const bool modeChanged = player.gameMode != gameMode;
            player.poseMesh = meshID;
            player.gameMode = gameMode;
            player.palette.clear();
            if (!firstMesh || modeChanged)
            {
                player.Stop();
            }
            if (gameMode && player.settings.playOnStart)
            {
                player.Play();
            }
        }
        if (!meshID)
        {
            continue;
        }
        if (const auto& skeleton = mResources.GetMesh(meshID).animation)
        {
            mEvaluations.push_back({&player, skeleton.get()});
        }
    }

    const double elapsed = std::isfinite(deltaTime) ? deltaTime : 0.0;
    const auto evaluate = [&](uint32_t begin, uint32_t end)
    {
        for (uint32_t index = begin; index < end; ++index)
        {
            const auto& work = mEvaluations[index];
            auto& player = *work.component;
            const auto* clip = work.skeleton->FindClip(player.settings.clip);
            if (clip)
            {
                player.time = std::clamp(player.time, 0.0, clip->duration);
                if (!player.dirty)
                {
                    Advance(player, *clip, elapsed);
                }
            }
            if (player.dirty)
            {
                work.skeleton->Evaluate(clip, player.time, player.globals, player.palette);
                player.dirty = false;
            }
        }
    };
    const auto count = static_cast<uint32_t>(mEvaluations.size());
    if (count < 32)
    {
        evaluate(0, count);
    }
    else
    {
        const auto task = mJobs.Dispatch(count, evaluate, 8, JobSystem::Priority::High);
        mJobs.WaitHighPriority(task);
    }
}

