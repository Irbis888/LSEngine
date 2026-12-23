#ifndef NOMINMAX
#define NOMINMAX
#endif

#include "AnimationSystem.h"
#include "JobSystem.h"
#include "ResourceManager.h"
#include "SceneSerializer.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <iostream>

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

    void FillPalette(const SkeletalAnimation& skeleton, const std::vector<glm::mat4>& globals,
        std::vector<SkinMatrix>& palette)
    {
        palette.resize(skeleton.bindings.size());
        for (size_t index = 0; index < skeleton.bindings.size(); ++index)
        {
            const auto& binding = skeleton.bindings[index];
            auto& matrix = palette[index];
            matrix.transform = globals[binding.node] * binding.inverseBind;
            const glm::mat3 linear(matrix.transform);
            const float determinant = glm::determinant(linear);
            matrix.normal = std::isfinite(determinant) && std::abs(determinant) > 1e-12f
                ? glm::mat4(glm::transpose(glm::inverse(linear))) : glm::mat4(1.0f);
        }
    }

    void Report(entt::registry& registry, entt::entity entity, AnimationComponent& component, std::string message)
    {
        if (!message.empty())
        {
            const auto* tag = registry.try_get<TagComponent>(entity);
            const auto* source = registry.try_get<MeshSourceComponent>(entity);
            const auto name = tag ? tag->tag : std::to_string(entt::to_integral(entity));
            const auto meshName = source ? source->mesh.path : std::string{};
            message = name + " [mesh " + meshName + ", graph " + component.settings.graph + "]: " + message;
        }
        if (component.diagnostic != message)
        {
            component.diagnostic = std::move(message);
            if (!component.diagnostic.empty())
            {
                std::cerr << "[Animation] " << component.diagnostic << std::endl;
            }
        }
    }

    void BindGraph(AnimationComponent& player, const std::shared_ptr<const AnimationStateMachine>& asset,
        const SkeletalAnimation& skeleton)
    {
        auto& instance = player.graph;
        std::vector<double> parameters;
        for (const auto& parameter : asset->parameters)
        {
            double value = parameter.defaultValue;
            if (instance.asset)
            {
                const auto oldIndex = instance.asset->FindParameter(parameter.name);
                if (oldIndex < instance.parameters.size() && instance.asset->parameters[oldIndex].type == parameter.type)
                {
                    value = instance.parameters[oldIndex];
                }
            }
            parameters.push_back(value);
        }
        instance.asset = asset;
        instance.parameters = std::move(parameters);
        if (!asset->FindState(instance.current))
        {
            instance.current = asset->initial;
            instance.phase = 0.0;
            instance.finished = false;
        }
        if (instance.previous && !asset->FindState(instance.previous))
        {
            instance.interrupted = true;
            instance.sourcePose = instance.pose;
        }
        instance.compatibilityError.clear();
        for (const auto& bone : asset->requiredBones)
        {
            const auto matches = std::count_if(skeleton.nodes.begin(), skeleton.nodes.end(),
                [&](const SkeletonNode& node) { return node.name == bone; });
            if (matches == 0)
            {
                instance.compatibilityError = "Incompatible skeleton: required bone '" + bone + "' is missing";
                break;
            }
            if (matches > 1)
            {
                instance.compatibilityError = "Incompatible skeleton: required bone '" + bone + "' matches multiple nodes";
                break;
            }
        }
        instance.validation.clear();
        for (const auto& state : asset->states)
        {
            const auto checkClip = [&](const std::string& clip)
            {
                if (instance.validation.empty() && (clip.empty() || !skeleton.FindClip(clip)))
                {
                    instance.validation = "State '" + state.name + "': clip '" + clip + "' is missing";
                }
            };
            if (state.blendSpace)
            {
                for (const auto& point : state.points)
                {
                    checkClip(point.clip);
                }
            }
            else
            {
                checkClip(state.clip);
            }
        }
        player.dirty = true;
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

    FillPalette(*this, globals, palette);
}

void SkeletalAnimation::SampleLocal(const AnimationClip* clip, double time,
    std::vector<AnimationLocalTransform>& pose) const
{
    pose.resize(nodes.size());
    for (size_t index = 0; index < nodes.size(); ++index)
    {
        const auto& node = nodes[index];
        auto& local = pose[index];
        if (clip)
        {
            const auto& track = clip->tracks[index];
            local.translation = Sample(track.translations, time, node.restTranslation, InterpolateVector);
            local.rotation = Sample(track.rotations, time, node.restRotation, InterpolateRotation);
            local.scale = Sample(track.scales, time, node.restScale, InterpolateVector);
        }
        else
        {
            local = {node.restTranslation, node.restRotation, node.restScale};
        }
    }
}

void SkeletalAnimation::BuildPalette(const std::vector<AnimationLocalTransform>& pose,
    std::vector<glm::mat4>& globals, std::vector<SkinMatrix>& palette) const
{
    globals.resize(nodes.size());
    for (size_t index = 0; index < nodes.size(); ++index)
    {
        const auto& node = nodes[index];
        const auto& local = pose[index];
        const auto matrix = glm::scale(glm::translate(glm::mat4(1.0f), local.translation) *
            glm::mat4_cast(local.rotation), local.scale);
        globals[index] = node.parent == SkeletonNode::NoParent ? matrix : globals[node.parent] * matrix;
    }
    FillPalette(*this, globals, palette);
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
    if (graph.asset)
    {
        graph.current = graph.asset->initial;
        graph.previous = 0;
        graph.phase = 0.0;
        graph.duration = 0.0f;
        graph.finished = false;
        graph.interrupted = false;
        graph.pose.clear();
        for (size_t index = 0; index < graph.parameters.size(); ++index)
        {
            graph.parameters[index] = graph.asset->parameters[index].defaultValue;
        }
    }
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

void AnimationComponent::SetGraphPreview(AnimationStateMachine preview)
{
    preview.Validate();
    auto graph = std::make_shared<const AnimationStateMachine>(std::move(preview));
    mPreviewReference = settings.graph;
    mGraphPreview = std::move(graph);
}

void AnimationComponent::ClearGraphPreview()
{
    mGraphPreview.reset();
    mPreviewReference.clear();
}

std::shared_ptr<const AnimationStateMachine> AnimationComponent::GraphPreview() const
{
    return mPreviewReference == settings.graph ? mGraphPreview : nullptr;
}

AnimationSystem::AnimationSystem(ResourceManager& resources, JobSystem& jobs)
    : mResources(resources), mJobs(jobs)
{
}

AnimationSystem::GraphResource& AnimationSystem::ResolveGraph(const std::string& reference)
{
    auto result = mGraphs.try_emplace(reference);
    auto& graph = result.first->second;
    graph.used = true;
    if (result.second)
    {
        try
        {
            graph.asset = std::make_shared<const AnimationStateMachine>(mResources.LoadAnimationGraphAsset(reference));
        }
        catch (const std::exception& error)
        {
            graph.error = error.what();
        }
    }
    return graph;
}

std::shared_ptr<const AnimationStateMachine> AnimationSystem::LoadGraph(const std::string& reference)
{
    const auto& graph = ResolveGraph(reference);
    if (!graph.asset)
    {
        throw std::runtime_error(graph.error);
    }
    return graph.asset;
}

std::string AnimationSystem::SaveGraph(const std::string& reference, const AnimationStateMachine& graph)
{
    const auto saved = mResources.SaveAnimationGraphAsset(reference, graph);
    mGraphs.clear();
    return saved;
}

void AnimationSystem::Update(entt::registry& registry, float deltaTime, bool gameMode)
{
    ZoneScoped;
    const auto start = std::chrono::steady_clock::now();
    mStatistics.active = 0;
    for (auto& entry : mGraphs)
    {
        entry.second.used = false;
    }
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
            player.graph = {};
            player.dirty = true;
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
            std::string error;
            if (mesh && !mesh->error.empty())
            {
                error = mesh->error;
            }
            else if (!player.settings.graph.empty())
            {
                error = "Incompatible skeleton: assign a skinned mesh to use this graph";
            }
            Report(registry, entity, player, std::move(error));
            continue;
        }
        const auto& resource = mResources.GetMesh(meshID);
        const auto& skeleton = resource.animation;
        std::string error;
        bool compatible = true;
        if (!player.settings.graph.empty())
        {
            if (player.graph.boundReference != player.settings.graph)
            {
                if (!player.GraphPreview())
                {
                    player.ClearGraphPreview();
                }
                player.graph = {};
                player.graph.boundReference = player.settings.graph;
                player.dirty = true;
            }
            const auto& graph = ResolveGraph(player.settings.graph);
            const auto preview = player.GraphPreview();
            const auto& asset = preview ? preview : graph.asset;
            error = graph.error;
            compatible = asset && skeleton;
            if (compatible)
            {
                if (player.graph.asset != asset)
                {
                    BindGraph(player, asset, *skeleton);
                }
                compatible = player.graph.compatibilityError.empty();
                error = compatible ? player.graph.validation : player.graph.compatibilityError;
            }
        }
        else
        {
            if (player.graph.asset || !player.graph.boundReference.empty())
            {
                player.ClearGraphPreview();
                player.graph = {};
                player.dirty = true;
            }
            if (skeleton && !skeleton->FindClip(player.settings.clip))
            {
                error = "Clip '" + player.settings.clip + "' is missing";
            }
        }
        if (!skeleton && resource.state != ResourceState::Loading)
        {
            error = resource.error.empty() ? "Incompatible skeleton: mesh contains no skin" : resource.error;
        }
        Report(registry, entity, player, std::move(error));
        if (skeleton)
        {
            mEvaluations.push_back({&player, skeleton.get(), compatible});
            if (compatible && player.playback == AnimationPlayback::Playing)
            {
                ++mStatistics.active;
            }
        }
    }

    const double elapsed = std::isfinite(deltaTime) ? (std::max)(deltaTime, 0.0f) : 0.0;
    const auto evaluate = [&](uint32_t begin, uint32_t end)
    {
        for (uint32_t index = begin; index < end; ++index)
        {
            const auto& work = mEvaluations[index];
            auto& player = *work.component;
            if (!work.compatible)
            {
                if (player.dirty)
                {
                    work.skeleton->Evaluate(nullptr, 0.0, player.globals, player.palette);
                    player.dirty = false;
                }
                continue;
            }
            if (player.graph.asset)
            {
                UpdateAnimationGraph(player, *work.skeleton, elapsed);
                continue;
            }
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
    std::erase_if(mGraphs, [](const auto& entry) { return !entry.second.used; });
    mStatistics.milliseconds = std::chrono::duration<double, std::milli>(
        std::chrono::steady_clock::now() - start).count();
}

