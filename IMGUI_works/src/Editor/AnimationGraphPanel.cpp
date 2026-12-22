#include "EditorContext.h"
#include "Engine.h"
#include <misc/cpp/imgui_stdlib.h>
#include <algorithm>
#include <cmath>
#include <cstdio>

namespace
{
    struct GraphEditor
    {
        entt::entity entity = entt::null;
        uint64_t generation = 0;
        std::string reference;
        std::string newPath = "Assets/Animation/AnimationStateMachine.lsres";
        std::string error;
        AnimationStateMachine draft;
        ImVec2 pan{16, 16};
        int state = 0;
        int transition = -1;
        int connectFrom = 0;
        bool dragging = false;
        bool loaded = false;
    };

    GraphEditor editor;

    const AnimationState* CurrentNode(const AnimationGraphInstance& player)
    {
        return player.asset ? player.asset->FindState(player.current) : nullptr;
    }

    void PickClip(const char* label, std::string& value, const SkeletalAnimation* skeleton)
    {
        ImGui::PushID(label);
        ImGui::InputText("Clip name", &value);
        if (skeleton && ImGui::BeginCombo("Imported clips", value.c_str()))
        {
            for (const auto& clip : skeleton->clips)
            {
                if (ImGui::Selectable(clip.name.c_str(), clip.name == value))
                {
                    value = clip.name;
                }
            }
            ImGui::EndCombo();
        }
        ImGui::PopID();
    }

    void ParameterPicker(const char* label, std::string& value, const std::string& type = {})
    {
        if (ImGui::BeginCombo(label, value.c_str()))
        {
            for (const auto& parameter : editor.draft.parameters)
            {
                if ((type.empty() || parameter.type == type) &&
                    ImGui::Selectable(parameter.name.c_str(), value == parameter.name))
                {
                    value = parameter.name;
                }
            }
            ImGui::EndCombo();
        }
    }

    glm::vec2 Difference(ImVec2 first, ImVec2 second)
    {
        return {first.x - second.x, first.y - second.y};
    }

    void DrawGraph(const AnimationGraphInstance& player, float width)
    {
        constexpr float nodeWidth = 128.0f;
        constexpr float nodeHeight = 46.0f;
        ImGui::InvisibleButton("Graph canvas", ImVec2(width, 340), ImGuiButtonFlags_MouseButtonLeft);
        const ImVec2 minimum = ImGui::GetItemRectMin();
        const ImVec2 maximum = ImGui::GetItemRectMax();
        const bool hovered = ImGui::IsItemHovered();
        const bool clicked = hovered && ImGui::IsMouseClicked(ImGuiMouseButton_Left);
        const ImVec2 mouse = ImGui::GetMousePos();
        const ImVec2 delta = ImGui::GetIO().MouseDelta;
        if (hovered && ImGui::IsMouseDragging(ImGuiMouseButton_Middle))
        {
            editor.pan.x += delta.x;
            editor.pan.y += delta.y;
        }
        if (!ImGui::IsMouseDown(ImGuiMouseButton_Left))
        {
            editor.dragging = false;
        }
        if (editor.dragging && ImGui::IsMouseDragging(ImGuiMouseButton_Left))
        {
            for (auto& state : editor.draft.states)
            {
                if (state.id == editor.state)
                {
                    state.position += glm::vec2(delta.x, delta.y);
                    break;
                }
            }
        }

        const auto Screen = [&](glm::vec2 position)
        {
            return ImVec2(minimum.x + editor.pan.x + position.x, minimum.y + editor.pan.y + position.y);
        };
        auto* draw = ImGui::GetWindowDrawList();
        draw->PushClipRect(minimum, maximum, true);
        draw->AddRectFilled(minimum, maximum, IM_COL32(22, 27, 35, 255), 5.0f);
        for (float column = minimum.x + std::fmod(editor.pan.x, 24.0f); column < maximum.x; column += 24.0f)
        {
            draw->AddLine(ImVec2(column, minimum.y), ImVec2(column, maximum.y), IM_COL32(42, 48, 57, 255));
        }
        for (float row = minimum.y + std::fmod(editor.pan.y, 24.0f); row < maximum.y; row += 24.0f)
        {
            draw->AddLine(ImVec2(minimum.x, row), ImVec2(maximum.x, row), IM_COL32(42, 48, 57, 255));
        }

        const AnimationState* clickedNode = nullptr;
        AnimationState any;
        any.name = "Any State";
        any.position = {212, 9};
        const auto anyOrigin = Screen(any.position);
        const bool clickedAny = clicked && mouse.x >= anyOrigin.x && mouse.x <= anyOrigin.x + nodeWidth &&
            mouse.y >= anyOrigin.y && mouse.y <= anyOrigin.y + nodeHeight;
        for (const auto& state : editor.draft.states)
        {
            const auto upperLeft = Screen(state.position);
            if (clicked && mouse.x >= upperLeft.x && mouse.x <= upperLeft.x + nodeWidth &&
                mouse.y >= upperLeft.y && mouse.y <= upperLeft.y + nodeHeight)
            {
                clickedNode = &state;
            }
        }
        if (clicked)
        {
            editor.state = clickedNode ? clickedNode->id : 0;
            editor.transition = -1;
            editor.dragging = clickedNode && !editor.connectFrom;
            if (clickedNode && editor.connectFrom && editor.connectFrom != clickedNode->id)
            {
                AnimationTransition edge;
                edge.from = (std::max)(0, editor.connectFrom);
                edge.to = clickedNode->id;
                editor.draft.transitions.push_back(edge);
                editor.transition = static_cast<int>(editor.draft.transitions.size() - 1);
                editor.state = 0;
                editor.connectFrom = 0;
            }
            if (clickedAny)
            {
                editor.connectFrom = -1;
            }
        }

        float nearestArrow = 9.0f;
        for (size_t index = 0; index < editor.draft.transitions.size(); ++index)
        {
            const auto& edge = editor.draft.transitions[index];
            const auto* from = edge.from == 0 ? &any : editor.draft.FindState(edge.from);
            const auto* to = editor.draft.FindState(edge.to);
            if (!from || !to)
            {
                continue;
            }
            const auto fromCenter = Screen(from->position + glm::vec2(nodeWidth, nodeHeight) * 0.5f);
            const auto toCenter = Screen(to->position + glm::vec2(nodeWidth, nodeHeight) * 0.5f);
            const auto vector = Difference(toCenter, fromCenter);
            if (glm::length(vector) < 1.0f)
            {
                continue;
            }
            const auto direction = glm::normalize(vector);
            const glm::vec2 perpendicular{-direction.y, direction.x};
            const auto extent = (std::min)(nodeWidth * 0.5f / (std::max)(std::abs(direction.x), 0.001f),
                nodeHeight * 0.5f / (std::max)(std::abs(direction.y), 0.001f));
            const glm::vec2 start = glm::vec2(fromCenter.x, fromCenter.y) + direction * extent + perpendicular * 7.0f;
            const glm::vec2 end = glm::vec2(toCenter.x, toCenter.y) - direction * extent + perpendicular * 7.0f;
            const glm::vec2 span = end - start;
            if (glm::dot(span, direction) <= 1.0f)
            {
                continue;
            }
            if (clicked && !clickedNode)
            {
                const auto relative = glm::vec2(mouse.x, mouse.y) - start;
                const float along = glm::clamp(glm::dot(relative, span) / glm::dot(span, span), 0.0f, 1.0f);
                const float distance = glm::length(relative - span * along);
                if (distance < nearestArrow)
                {
                    nearestArrow = distance;
                    editor.transition = static_cast<int>(index);
                }
            }
            const bool active = player.duration > 0.0f && (edge.from == 0 || player.previous == edge.from) &&
                player.current == edge.to;
            const ImU32 color = active ? IM_COL32(82, 231, 160, 255) :
                (editor.transition == static_cast<int>(index) ? IM_COL32(250, 193, 95, 255) : IM_COL32(106, 137, 171, 230));
            const auto arrowBase = end - direction * 11.0f;
            draw->AddLine(ImVec2(start.x, start.y), ImVec2(end.x, end.y), color, active ? 3.5f : 1.5f);
            draw->AddTriangleFilled(ImVec2(end.x, end.y),
                ImVec2(arrowBase.x + perpendicular.x * 5, arrowBase.y + perpendicular.y * 5),
                ImVec2(arrowBase.x - perpendicular.x * 5, arrowBase.y - perpendicular.y * 5), color);
        }
        for (const auto& state : editor.draft.states)
        {
            const auto upperLeft = Screen(state.position);
            const auto lowerRight = Screen(state.position + glm::vec2(nodeWidth, nodeHeight));
            const bool active = state.id == player.current;
            const auto color = active ? IM_COL32(30, 104, 78, 255) : IM_COL32(43, 61, 85, 255);
            const auto border = state.id == editor.state ? IM_COL32(250, 193, 95, 255) : IM_COL32(109, 145, 180, 255);
            draw->AddRectFilled(upperLeft, lowerRight, color, 5.0f);
            draw->AddRect(upperLeft, lowerRight, border, 5.0f);
            draw->PushClipRect(upperLeft, lowerRight, true);
            draw->AddText(ImVec2(upperLeft.x + 8, upperLeft.y + 6), IM_COL32_WHITE, state.name.c_str());
            const char* type = state.blendSpace ? "Blend Space 2D" : "Clip";
            const auto subtitle = state.id == editor.draft.initial ? std::string("Start / ") + type : type;
            draw->AddText(ImVec2(upperLeft.x + 8, upperLeft.y + 24), IM_COL32(180, 205, 235, 255), subtitle.c_str());
            draw->PopClipRect();
        }
        draw->AddRectFilled(anyOrigin, Screen(any.position + glm::vec2(nodeWidth, nodeHeight)), IM_COL32(69, 58, 101, 255), 5.0f);
        draw->AddText(ImVec2(anyOrigin.x + 8, anyOrigin.y + 13), IM_COL32_WHITE, any.name.c_str());
        draw->PopClipRect();
    }

    void BlendPlane(const AnimationState& state, const AnimationGraphInstance& player)
    {
        const float width = (std::max)(80.0f, ImGui::GetContentRegionAvail().x);
        ImGui::InvisibleButton("Blend space plane", ImVec2(width, 158));
        const ImVec2 minimum = ImGui::GetItemRectMin();
        const ImVec2 maximum = ImGui::GetItemRectMax();
        const ImVec2 center{(minimum.x + maximum.x) * 0.5f, (minimum.y + maximum.y) * 0.5f};
        glm::vec2 extent(1.0f);
        for (const auto& point : state.points)
        {
            extent = glm::max(extent, glm::abs(point.position));
        }
        const auto Plot = [&](glm::vec2 position)
        {
            const auto normalized = glm::clamp(position / extent, glm::vec2(-1), glm::vec2(1));
            return ImVec2(center.x + normalized.x * (width * 0.5f - 14), center.y - normalized.y * 64);
        };
        auto* draw = ImGui::GetWindowDrawList();
        draw->PushClipRect(minimum, maximum, true);
        draw->AddRectFilled(minimum, maximum, IM_COL32(22, 27, 35, 255), 4.0f);
        draw->AddLine(ImVec2(minimum.x, center.y), ImVec2(maximum.x, center.y), IM_COL32(78, 100, 123, 255));
        draw->AddLine(ImVec2(center.x, minimum.y), ImVec2(center.x, maximum.y), IM_COL32(78, 100, 123, 255));
        for (size_t index = 0; index < state.points.size(); ++index)
        {
            const auto position = Plot(state.points[index].position);
            draw->AddCircleFilled(position, 4.0f, IM_COL32(137, 189, 238, 255));
            const auto label = std::to_string(index + 1);
            draw->AddText(ImVec2(position.x + 5, position.y - 11), IM_COL32_WHITE, label.c_str());
        }
        if (player.current == state.id)
        {
            draw->AddCircle(Plot(player.blendInput), 8.0f, IM_COL32(95, 241, 161, 255), 0, 2.5f);
        }
        draw->PopClipRect();
        ImGui::TextDisabled("X %s   Y %s", state.longitudinal.c_str(), state.lateral.c_str());
    }

    void EditState(AnimationState& state, const SkeletalAnimation* skeleton, AnimationComponent& instance)
    {
        ImGui::InputText("State name", &state.name);
        ImGui::Checkbox("Blend Space 2D", &state.blendSpace);
        ImGui::Checkbox("Loop", &state.loop);
        if (!state.loop)
        {
            ImGui::Checkbox("Lock until clip ends", &state.lockUntilFinished);
        }
        else
        {
            state.lockUntilFinished = false;
        }
        ImGui::DragFloat("State speed", &state.speed, 0.05f, 0.0f, 16.0f, "%.2fx", ImGuiSliderFlags_AlwaysClamp);
        ImGui::InputText("Phase group", &state.phaseGroup);
        if (!state.blendSpace)
        {
            PickClip("State clip", state.clip, skeleton);
        }
        else
        {
            ParameterPicker("X axis", state.longitudinal, "float");
            ParameterPicker("Y axis", state.lateral, "float");
            BlendPlane(state, instance.graph);
            for (size_t index = 0; index < state.points.size(); ++index)
            {
                ImGui::PushID(static_cast<int>(index));
                const auto label = "Point " + std::to_string(index + 1);
                if (ImGui::TreeNode(label.c_str()))
                {
                    auto& point = state.points[index];
                    ImGui::DragFloat2("Coordinates", &point.position.x, 0.05f);
                    PickClip("Point clip", point.clip, skeleton);
                    if (ImGui::SmallButton("Remove point"))
                    {
                        state.points.erase(state.points.begin() + index);
                        ImGui::TreePop();
                        ImGui::PopID();
                        break;
                    }
                    ImGui::TreePop();
                }
                ImGui::PopID();
            }
            if (ImGui::SmallButton("Add point"))
            {
                state.points.push_back({{static_cast<float>(state.points.size()), 0}, state.clip});
            }
        }
        if (ImGui::Button("Make initial"))
        {
            editor.draft.initial = state.id;
        }
        ImGui::SameLine();
        if (ImGui::Button("Connect to..."))
        {
            editor.connectFrom = state.id;
        }
        ImGui::SameLine();
        if (ImGui::Button("Delete state"))
        {
            const int id = state.id;
            std::erase_if(editor.draft.transitions, [&](const auto& edge) { return edge.from == id || edge.to == id; });
            std::erase_if(editor.draft.states, [&](const auto& node) { return node.id == id; });
            if (editor.draft.initial == id)
            {
                editor.draft.initial = editor.draft.states.empty() ? 0 : editor.draft.states.front().id;
            }
            editor.state = 0;
            editor.connectFrom = 0;
        }
    }

    void EditTransition(AnimationTransition& edge)
    {
        const char* from = edge.from == 0 ? "Any State" : editor.draft.FindState(edge.from)->name.c_str();
        ImGui::Text("%s -> %s", from, editor.draft.FindState(edge.to)->name.c_str());
        ImGui::InputInt("Priority", &edge.priority);
        ImGui::DragFloat("Cross-fade (s)", &edge.duration, 0.01f, 0.0f, 10.0f, "%.3f", ImGuiSliderFlags_AlwaysClamp);
        ImGui::Checkbox("Wait for one-shot end", &edge.onFinished);
        for (size_t index = 0; index < edge.conditions.size(); ++index)
        {
            ImGui::PushID(static_cast<int>(index));
            auto& condition = edge.conditions[index];
            ParameterPicker("Parameter", condition.parameter);
            if (ImGui::BeginCombo("Comparison", condition.operation.c_str()))
            {
                for (const char* operation : {"==", "!=", "<", "<=", ">", ">="})
                {
                    if (ImGui::Selectable(operation, condition.operation == operation))
                    {
                        condition.operation = operation;
                    }
                }
                ImGui::EndCombo();
            }
            ImGui::InputDouble("Value", &condition.value, 0.0, 0.0, "%.3f");
            if (ImGui::SmallButton("Remove condition"))
            {
                edge.conditions.erase(edge.conditions.begin() + index);
                ImGui::PopID();
                break;
            }
            ImGui::Separator();
            ImGui::PopID();
        }
        if (ImGui::Button("Add condition"))
        {
            AnimationCondition condition;
            if (!editor.draft.parameters.empty())
            {
                condition.parameter = editor.draft.parameters.front().name;
            }
            edge.conditions.push_back(condition);
        }
        ImGui::SameLine();
        if (ImGui::Button("Delete transition"))
        {
            editor.draft.transitions.erase(editor.draft.transitions.begin() + editor.transition);
            editor.transition = -1;
        }
    }

    void EditParameters()
    {
        if (!ImGui::CollapsingHeader("Parameter declarations"))
        {
            return;
        }
        for (size_t index = 0; index < editor.draft.parameters.size(); ++index)
        {
            ImGui::PushID(static_cast<int>(index));
            auto& parameter = editor.draft.parameters[index];
            ImGui::InputText("Name", &parameter.name);
            if (ImGui::BeginCombo("Type", parameter.type.c_str()))
            {
                for (const char* type : {"bool", "float", "int", "trigger"})
                {
                    if (ImGui::Selectable(type, parameter.type == type))
                    {
                        parameter.type = type;
                        parameter.defaultValue = 0.0;
                    }
                }
                ImGui::EndCombo();
            }
            ImGui::InputDouble("Default", &parameter.defaultValue);
            if (ImGui::SmallButton("Remove parameter"))
            {
                editor.draft.parameters.erase(editor.draft.parameters.begin() + index);
                ImGui::PopID();
                break;
            }
            ImGui::PopID();
        }
        if (ImGui::Button("Add parameter"))
        {
            editor.draft.parameters.push_back({"Parameter " + std::to_string(editor.draft.parameters.size() + 1)});
        }
    }

    void DrawClipWeights(const std::vector<AnimationClipWeight>& clips, const SkeletalAnimation* skeleton,
        float factor, const char* role)
    {
        for (const auto& clip : clips)
        {
            if (clip.weight < 0.0005f)
            {
                continue;
            }
            const char* name = clip.name.empty() ? "(empty clip name)" : clip.name.c_str();
            const bool available = skeleton && !clip.name.empty() && skeleton->FindClip(clip.name);
            ImGui::TextWrapped("%s%s%s", name, role, available ? "" : " - bind pose fallback");
            ImGui::ProgressBar(clip.weight * factor, ImVec2(-1, ImGui::GetTextLineHeight()));
        }
    }

    void DrawInstance(AnimationComponent& instance, const SkeletalAnimation* skeleton)
    {
        auto& player = instance.graph;
        const auto* state = CurrentNode(player);
        ImGui::SeparatorText("Live instance");
        if (ImGui::Button("Play"))
        {
            instance.Play();
        }
        ImGui::SameLine();
        if (ImGui::Button("Pause"))
        {
            instance.Pause();
        }
        ImGui::SameLine();
        if (ImGui::Button("Stop"))
        {
            instance.Stop();
        }
        ImGui::SetNextItemWidth(-125.0f);
        ImGui::DragFloat("Instance speed", &instance.settings.speed, 0.05f, 0.0f, 16.0f, "%.2fx", ImGuiSliderFlags_AlwaysClamp);
        if (!state)
        {
            ImGui::TextDisabled("Waiting for a bound animation graph.");
            return;
        }
        for (const auto& parameter : player.asset->parameters)
        {
            if (parameter.type == "trigger" && ImGui::Button(parameter.name.c_str()))
            {
                instance.Trigger(parameter.name);
            }
        }
        ImGui::TextWrapped("State: %s", state->name.c_str());
        if (!player.compatibilityError.empty())
        {
            ImGui::TextWrapped("Bind pose - graph evaluation is blocked by the incompatible skeleton.");
            return;
        }
        char timeLabel[64];
        std::snprintf(timeLabel, sizeof(timeLabel), "Normalized time %.3f / 1", player.phase);
        ImGui::ProgressBar(static_cast<float>(player.phase), ImVec2(-1, 0), timeLabel);
        float progress = 1.0f;
        if (player.duration > 0.0f)
        {
            const auto* from = player.asset->FindState(player.previous);
            ImGui::TextWrapped("Blending from %s", player.interrupted ? "previous blended pose" : (from ? from->name.c_str() : "pose"));
            progress = player.elapsed / player.duration;
            DrawClipWeights(player.sourceWeights, skeleton, 1.0f - progress, " (outgoing)");
        }
        DrawClipWeights(player.weights, skeleton, progress, player.duration > 0.0f ? " (incoming)" : "");
        if (state->blendSpace && ImGui::CollapsingHeader("Blend space plot"))
        {
            ImGui::Text("Velocity (local)  %.2f, %.2f", player.blendInput.x, player.blendInput.y);
            ImGui::PushID("live");
            BlendPlane(*state, player);
            ImGui::PopID();
        }
        ImGui::SeparatorText("Parameters");
        for (size_t index = 0; index < player.parameters.size(); ++index)
        {
            const auto& parameter = player.asset->parameters[index];
            if (parameter.type == "float")
            {
                float value = static_cast<float>(player.parameters[index]);
                if (ImGui::DragFloat(parameter.name.c_str(), &value, 0.05f))
                {
                    instance.SetFloat(parameter.name, value);
                }
            }
            if (parameter.type == "int")
            {
                int value = static_cast<int>(player.parameters[index]);
                if (ImGui::InputInt(parameter.name.c_str(), &value))
                {
                    instance.SetInt(parameter.name, value);
                }
            }
            if (parameter.type == "bool")
            {
                bool value = player.parameters[index] != 0.0;
                if (ImGui::Checkbox(parameter.name.c_str(), &value))
                {
                    instance.SetBool(parameter.name, value);
                }
            }
        }
    }

    void DrawDiagnostics(Engine& engine, AnimationComponent& instance)
    {
        ImGui::TextWrapped("Test the live instance. Reloading the scene restores the graph saved on disk.");
        const bool testClip = ImGui::Button("Test missing clip");
        const bool testBone = ImGui::Button("Test unknown bone");
        if (testClip || testBone)
        {
            try
            {
                auto preview = *engine.GetAnimation().LoadGraph(editor.reference);
                const int target = preview.FindState(instance.graph.current) ? instance.graph.current : preview.initial;
                auto state = std::find_if(preview.states.begin(), preview.states.end(),
                    [target](const AnimationState& candidate) { return candidate.id == target; });
                if (testBone)
                {
                    preview.requiredBones.emplace_back("__diagnostic_missing_bone__");
                }
                else if (state->blendSpace)
                {
                    const auto& weights = instance.graph.weights;
                    const auto dominant = std::max_element(weights.begin(), weights.end(),
                        [](const AnimationClipWeight& left, const AnimationClipWeight& right)
                        {
                            return left.weight < right.weight;
                        });
                    auto point = state->points.begin();
                    if (dominant != weights.end())
                    {
                        const auto found = std::find_if(state->points.begin(), state->points.end(),
                            [&](const AnimationBlendPoint& candidate) { return candidate.clip == dominant->name; });
                        if (found != state->points.end())
                        {
                            point = found;
                        }
                    }
                    point->clip = "__diagnostic_missing_clip__";
                }
                else
                {
                    state->clip = "__diagnostic_missing_clip__";
                }
                instance.SetGraphPreview(std::move(preview));
                editor.error.clear();
            }
            catch (const std::exception& error)
            {
                editor.error = error.what();
            }
        }
        ImGui::BeginDisabled(!instance.GraphPreview());
        if (ImGui::Button("Clear test override"))
        {
            instance.ClearGraphPreview();
        }
        ImGui::EndDisabled();
        ImGui::BeginDisabled(engine.IsSceneLoading() || engine.GetScenePath().empty());
        if (ImGui::Button("Reload scene from disk"))
        {
            engine.LoadScene(engine.GetScenePath(), editor.error);
        }
        ImGui::EndDisabled();
        if (instance.GraphPreview())
        {
            ImGui::TextDisabled("Test override active for this instance");
        }
        else if (instance.diagnostic.empty())
        {
            ImGui::TextDisabled("No animation errors");
        }
    }
}

void Editor_DrawAnimationGraph(EditorContext& context)
{
    if (!context.showAnimationGraph || !context.engine || !context.registry)
    {
        return;
    }
    const auto* viewport = ImGui::GetMainViewport();
    const float width = (std::min)(960.0f, viewport->WorkSize.x * 0.66f);
    ImGui::SetNextWindowPos(ImVec2(viewport->WorkPos.x + viewport->WorkSize.x - width - 8.0f,
        viewport->WorkPos.y + 94.0f), ImGuiCond_FirstUseEver);
    ImGui::SetNextWindowSize(ImVec2(width, (std::min)(745.0f, viewport->WorkSize.y - 110.0f)), ImGuiCond_FirstUseEver);
    if (!ImGui::Begin("Animation State Machine###AnimationStateMachineGraph", &context.showAnimationGraph))
    {
        ImGui::End();
        return;
    }
    auto& engine = *context.engine;
    auto& demo = engine.GetAnimationDemo();
    const auto controlled = demo.ControlledEntity(*context.registry);
    const bool usesScript = engine.IsAnimationDemoUsingScript();
    auto entity = context.selected;
    if (demo.simulate || !context.registry->valid(entity) ||
        !context.registry->all_of<AnimationComponent>(entity))
    {
        entity = controlled;
    }
    if (controlled != entt::null)
    {
        if (ImGui::Button(demo.simulate ? "Stop Simulation" : "Simulate in Editor"))
        {
            std::string error;
            if (!engine.SetAnimationDemoSimulation(!demo.simulate, error))
            {
                context.statusMessage = error;
            }
            else if (demo.simulate)
            {
                context.showStatistics = true;
                Editor_SelectEntity(context, controlled);
                entity = controlled;
            }
        }
        ImGui::SameLine();
        ImGui::BeginDisabled(!demo.simulate);
        if (!usesScript)
        {
            if (ImGui::Button(demo.orbit ? "Stop orbit" : "Start orbit"))
            {
                demo.orbit = !demo.orbit;
            }
            ImGui::SameLine();
        }
        ImGui::Checkbox("Manual parameters", &demo.overrideParameters);
        ImGui::SetItemTooltip("Suspend controller input to set graph parameters by hand.");
        ImGui::EndDisabled();
        if (usesScript)
        {
            ImGui::TextWrapped("Left click the ground in the Viewport or preview. Shift run, 1 stand, 2 crouch, 3 crawl, Space attack.");
        }
        else
        {
            ImGui::TextUnformatted("W/S forward/back   A/D strafe   Shift run   1 stand   2 crouch   3 crawl   Space attack   O orbit");
        }
    }
    auto* instance = context.registry->valid(entity) ? context.registry->try_get<AnimationComponent>(entity) : nullptr;
    if (!instance)
    {
        ImGui::TextDisabled("Select a character with an Animation component.");
        ImGui::End();
        return;
    }
    const auto* tag = context.registry->try_get<TagComponent>(entity);
    if (tag)
    {
        ImGui::TextUnformatted(tag->tag.c_str());
    }
    const auto* mesh = context.registry->try_get<MeshComponent>(entity);
    const auto* skeleton = mesh && mesh->meshID ? context.resources->GetMesh(mesh->meshID).animation.get() : nullptr;
    if (editor.entity != entity || editor.generation != engine.GetSceneGeneration() || editor.reference != instance->settings.graph)
    {
        editor = {};
        editor.entity = entity;
        editor.generation = engine.GetSceneGeneration();
        editor.reference = instance->settings.graph;
        if (!editor.reference.empty())
        {
            try
            {
                editor.draft = *engine.GetAnimation().LoadGraph(editor.reference);
                editor.state = editor.draft.initial;
                editor.loaded = true;
            }
            catch (const std::exception& error)
            {
                editor.error = error.what();
            }
        }
    }
    if (editor.reference.empty())
    {
        ImGui::InputText("New graph path", &editor.newPath);
        if (ImGui::Button("Create and assign graph"))
        {
            try
            {
                if (std::filesystem::exists(context.resources->ResolveAssetPath(editor.newPath)))
                {
                    throw std::runtime_error("Choose a new resource path or assign an existing graph in the Inspector");
                }
                AnimationState state;
                state.id = 1;
                state.name = "Initial";
                state.clip = skeleton && !skeleton->clips.empty() ? skeleton->clips.front().name : "Idle";
                editor.draft.initial = state.id;
                editor.draft.states = {state};
                instance->settings.graph = engine.GetAnimation().SaveGraph(editor.newPath, editor.draft);
            }
            catch (const std::exception& error)
            {
                editor.error = error.what();
            }
        }
    }
    if (!editor.error.empty())
    {
        ImGui::TextWrapped("%s", editor.error.c_str());
    }
    if (!instance->diagnostic.empty())
    {
        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1, 0.57f, 0.42f, 1));
        ImGui::TextWrapped("%s", instance->diagnostic.c_str());
        ImGui::PopStyleColor();
    }
    if (!editor.loaded)
    {
        ImGui::End();
        return;
    }
    const auto& statistics = engine.GetAnimation().GetStatistics();
    ImGui::Text("Active instances: %zu   Animation CPU: %.3f ms", statistics.active, statistics.milliseconds);
    ImGui::SetItemTooltip("Latest CPU update, including graph evaluation, blending, palette and job wait. Excludes GPU skinning.");
    if (ImGui::Button("Save graph"))
    {
        try
        {
            engine.GetAnimation().SaveGraph(editor.reference, editor.draft);
            editor.error.clear();
        }
        catch (const std::exception& error)
        {
            editor.error = error.what();
        }
    }
    ImGui::SameLine();
    if (ImGui::Button("Revert edits"))
    {
        editor.entity = entt::null;
    }
    ImGui::SameLine();
    if (ImGui::Button("Add state"))
    {
        AnimationState state;
        for (const auto& other : editor.draft.states)
        {
            state.id = (std::max)(state.id, other.id);
        }
        ++state.id;
        state.name = "State " + std::to_string(state.id);
        state.clip = skeleton && !skeleton->clips.empty() ? skeleton->clips.front().name : "Idle";
        state.position = {30.0f, 48.0f + static_cast<float>(editor.draft.states.size()) * 20.0f};
        editor.draft.states.push_back(state);
        if (editor.draft.initial == 0)
        {
            editor.draft.initial = state.id;
        }
        editor.state = state.id;
        editor.transition = -1;
    }
    ImGui::SameLine();
    if (editor.connectFrom)
    {
        if (ImGui::SmallButton("Cancel connection"))
        {
            editor.connectFrom = 0;
        }
    }
    else
    {
        ImGui::TextDisabled("Drag nodes / Middle mouse pans");
    }
    const float graphWidth = ImGui::GetContentRegionAvail().x * 0.61f;
    ImGui::BeginChild("Graph column", ImVec2(graphWidth, 0), ImGuiChildFlags_Borders);
    const auto drawPreview = [&]
    {
        auto& sceneViewport = context.viewport;
        const auto available = ImGui::GetContentRegionAvail();
        const float aspect = sceneViewport.visible ?
            static_cast<float>(sceneViewport.width) / sceneViewport.height : 1.65f;
        const ImVec2 uvMinimum = sceneViewport.visible ? ImVec2(0, 0.30f) : ImVec2(0, 0);
        const ImVec2 uvMaximum = sceneViewport.visible ? ImVec2(1, 0.89f) : ImVec2(1, 1);
        const float verticalFraction = uvMaximum.y - uvMinimum.y;
        const float previewWidth = (std::min)({420.0f, available.x,
            (std::max)(110.0f, available.y - 28.0f) * aspect / verticalFraction});
        if (previewWidth < 1.0f)
        {
            return;
        }
        const float previewHeight = previewWidth * verticalFraction / aspect;
        if (!sceneViewport.visible)
        {
            const auto pixelScale = ImGui::GetIO().DisplayFramebufferScale;
            sceneViewport.width = (std::max)(1u, static_cast<uint32_t>(previewWidth * pixelScale.x));
            sceneViewport.height = (std::max)(1u, static_cast<uint32_t>(previewHeight * pixelScale.y));
        }
        const auto texture = engine.GetRenderer().ResizeEditorViewport(sceneViewport.width, sceneViewport.height);
        sceneViewport.animationPreviewVisible = texture != 0;
        if (!texture)
        {
            return;
        }
        ImGui::Image(ImTextureID(texture), ImVec2(previewWidth, previewHeight), uvMinimum, uvMaximum);
        if (usesScript)
        {
            sceneViewport.animationPreviewHovered = ImGui::IsItemHovered();
            sceneViewport.ReadImageClick(uvMinimum, uvMaximum);
        }
    };
    if (!context.viewport.visible)
    {
        drawPreview();
    }
    DrawGraph(instance->graph, ImGui::GetContentRegionAvail().x);
    if (demo.simulate && context.viewport.visible)
    {
        drawPreview();
    }
    EditParameters();
    ImGui::EndChild();
    ImGui::SameLine();
    ImGui::BeginChild("Graph inspector", ImVec2(0, 0), ImGuiChildFlags_Borders);
    if (ImGui::BeginTabBar("Graph views"))
    {
        if (ImGui::BeginTabItem("Live"))
        {
            DrawInstance(*instance, skeleton);
            ImGui::EndTabItem();
        }
        if (ImGui::BeginTabItem("Diagnostics"))
        {
            DrawDiagnostics(engine, *instance);
            ImGui::EndTabItem();
        }
        const ImGuiTabItemFlags selectionFlags = editor.dragging ? ImGuiTabItemFlags_SetSelected : ImGuiTabItemFlags_None;
        if (ImGui::BeginTabItem("Selection", nullptr, selectionFlags))
        {
            if (editor.transition >= 0)
            {
                EditTransition(editor.draft.transitions[editor.transition]);
            }
            else
            {
                for (auto& state : editor.draft.states)
                {
                    if (state.id == editor.state)
                    {
                        EditState(state, skeleton, *instance);
                        break;
                    }
                }
            }
            ImGui::EndTabItem();
        }
        ImGui::EndTabBar();
    }
    ImGui::EndChild();
    ImGui::End();
}
