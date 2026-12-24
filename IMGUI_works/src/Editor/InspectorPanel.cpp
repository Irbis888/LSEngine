#include "MeshEditor.h"
#include "EditorContext.h"

#include <imgui.h>
#include <Commons.h>
#include <cstring>
#include <Engine.h>
#include <ScriptSystem.h>
#include <AssetPaths.h>
#include <cmath>
#include "TerrainPanel.h"
#include "MaterialEditor.h"
#include "TextureThumbnails.h"
#include "EditorProject.h"
#include <Terrain.h>
#include <ResourceManager.h>
#include <SceneSerializer.h>

// Texture slot of a mesh material. Returns true when the path changed (Browse, Enter, Clear).
static bool DrawTexturePath(EditorContext& ctx, const char* label, std::wstring& texture)
{
    bool changed = false;
    ImGui::PushID(label);
    Editor_DrawTextureThumbnail(ctx, texture);
    char text[4097]{};
    strncpy_s(text, AssetPaths::ToUtf8(texture).c_str(), sizeof(text) - 1);
    ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x * 0.55f);
    if (ImGui::InputText(label, text, sizeof(text), ImGuiInputTextFlags_EnterReturnsTrue))
    {
        texture = AssetPaths::FromUtf8(text).wstring();
        changed = true;
    }
    ImGui::SetItemTooltip("Project-relative image path (PNG, TGA, DDS...). Press Enter to apply.");
    ImGui::SameLine();
    if (ImGui::Button("Browse..."))
    {
        const auto file = EditorProject::PickOpenFile(L"Choose texture", ctx.engine->GetAssetRoot() / L"Assets" / L"Textures",
            L"Images (*.png;*.tga;*.dds;*.jpg;*.bmp)", L"*.png;*.tga;*.dds;*.jpg;*.jpeg;*.bmp");
        if (!file.empty())
        {
            try
            {
                texture = AssetPaths::FromUtf8(EditorProject::ImportTexture(ctx, file)).wstring();
                changed = true;
            }
            catch (const std::exception& error) { ctx.statusMessage = std::string("Texture import failed: ") + error.what(); }
        }
    }
    ImGui::SetItemTooltip("Files outside the project are copied into Assets/Textures.");
    ImGui::SameLine();
    if (ImGui::Button("Clear") && !texture.empty()) { texture.clear(); changed = true; }
    ImGui::PopID();
    return changed;
}

static void DrawMaterialEditor(EditorContext& ctx, entt::entity entity)
{
    auto* mesh = ctx.registry->try_get<MeshComponent>(entity);
    auto* source = ctx.registry->try_get<MeshSourceComponent>(entity);
    if (!mesh || !source || !ctx.resources || !ctx.engine) return;
    if (!ImGui::CollapsingHeader("Material", ImGuiTreeNodeFlags_DefaultOpen)) return;
    auto& stored = source->mesh.material;
    MaterialDesc material = stored ? *stored : MaterialDesc{};
    if (!stored)
    {
        const auto* tag = ctx.registry->try_get<TagComponent>(entity);
        material.name = (tag ? tag->tag : std::string("Entity")) + " Material";
        ImGui::TextDisabled("Model materials are used. Changes override every submesh.");
    }
    bool changed = false;
    ImGui::ColorEdit3("Color", &material.color.x);
    changed |= ImGui::IsItemDeactivatedAfterEdit();
    ImGui::SliderFloat("Roughness", &material.roughness, 0.0f, 1.0f);
    changed |= ImGui::IsItemDeactivatedAfterEdit();
    changed |= DrawTexturePath(ctx, "Albedo", material.albedoTexture);
    changed |= DrawTexturePath(ctx, "Normal", material.normalTexture);
    if (stored && !changed)
    {
        // Keep the live drag preview in the description; the GPU material updates on release.
        stored->color = material.color;
        stored->roughness = material.roughness;
    }
    if (changed) EditorProject::ApplyMaterial(ctx, entity, material);
}

static void DrawScriptEditor(EditorContext& ctx, entt::entity entity)
{
    if (!ctx.engine) return;
    auto& registry = *ctx.registry;
    const bool canEdit = Editor_CanEditComponents();
    auto* component = registry.try_get<ScriptComponent>(entity);
    if (!component)
    {
        ImGui::BeginDisabled(!canEdit);
        if (ImGui::Button("Add Lua Script")) registry.emplace<ScriptComponent>(entity);
        ImGui::EndDisabled();
        return;
    }
    if (!ImGui::CollapsingHeader("Lua Script", ImGuiTreeNodeFlags_DefaultOpen)) return;
    auto& scripts = ctx.engine->GetScripts();
    ImGui::TextWrapped("State: %s", scripts.GetStatus(entity).c_str());
    const auto runtimeError = scripts.GetError(entity);
    if (!runtimeError.empty()) ImGui::TextWrapped("%s", runtimeError.c_str());
    ImGui::BeginDisabled(ctx.engine->IsSceneLoading());
    ImGui::Checkbox("Script enabled", &component->enabled);
    ImGui::EndDisabled();
    ImGui::SetItemTooltip("Disabling pauses callbacks/events and preserves the instance. Init is not repeated on re-enable.");
    ImGui::BeginDisabled(!canEdit);
    char path[4097]{};
    strncpy_s(path, component->path.c_str(), sizeof(path) - 1);
    if (ImGui::InputText("Lua file", path, sizeof(path))) component->path = path;
    ImGui::SetItemTooltip("UTF-8 path relative to the asset root, for example Scripts/Rotate.lua. Reload is Edit-only.");
    bool reload = ImGui::Button("Reload description");
    ImGui::SameLine();
    if (ImGui::Button("Reset parameter overrides")) component->parameters.clear();
    ImGui::EndDisabled();
    if (!canEdit) ImGui::TextDisabled("File, parameters and Reload are editable only outside Play.");
    if (!component->path.empty())
    {
        try
        {
            if (reload) component->path = AssetPaths::ScriptPath(ctx.engine->GetAssetRoot(), component->path);
            const auto& description = scripts.Describe(component->path, reload);
            if (!description.error.empty()) ImGui::TextWrapped("%s", description.error.c_str());
            ImGui::BeginDisabled(!canEdit);
            for (const auto& [name, defaultValue] : description.defaults)
            {
                ImGui::PushID(name.c_str());
                const auto existing = component->parameters.find(name);
                auto value = existing == component->parameters.end() ? defaultValue : existing->second;
                if (value.index() != defaultValue.index())
                {
                    ImGui::TextWrapped("%s: incompatible type, expected %s. Reset overrides.", name.c_str(), ScriptValueType(defaultValue));
                    ImGui::PopID();
                    continue;
                }
                bool changed = false;
                if (auto* v = std::get_if<bool>(&value)) changed = ImGui::Checkbox(name.c_str(), v);
                else if (auto* v = std::get_if<double>(&value))
                { changed = ImGui::InputDouble(name.c_str(), v, 0.1, 1, "%.5f"); if (!std::isfinite(*v)) changed = false; }
                else if (auto* v = std::get_if<glm::vec3>(&value))
                { changed = ImGui::DragFloat3(name.c_str(), &v->x, 0.01f); }
                else
                {
                    char text[4097]{};
                    strncpy_s(text, std::get<std::string>(value).c_str(), sizeof(text) - 1);
                    changed = ImGui::InputText(name.c_str(), text, sizeof(text));
                    if (changed) value = std::string(text);
                }
                if (changed) component->parameters[name] = std::move(value);
                ImGui::PopID();
            }
            for (const auto& [name, value] : component->parameters)
                if (!description.defaults.contains(name)) ImGui::TextWrapped("Unknown parameter: %s. Reset overrides.", name.c_str());
            ImGui::EndDisabled();
        }
        catch (const std::exception& error) { ImGui::TextWrapped("%s", error.what()); }
    }
    ImGui::BeginDisabled(!canEdit);
    if (ImGui::Button("Remove ScriptComponent")) registry.remove<ScriptComponent>(entity);
    ImGui::EndDisabled();
}

static void DrawTransformEditor(TransformComponent& t)
{
    ImGui::DragFloat3("Position", &t.position.x, 0.05f);
    ImGui::DragFloat3("Rotation", &t.rotation.x, 0.5f);
    ImGui::DragFloat3("Scale", &t.scale.x, 0.05f, 0.001f, 100.0f);
}

static void DrawDirectionalLightEditor(DirectionalLightComponent& light)
{
    ImGui::Checkbox("Enabled", &light.enabled);
    ImGui::ColorEdit3("Color", &light.color.x);
    ImGui::DragFloat("Intensity", &light.intensity, 0.05f, 0.0f, 100.0f);
    ImGui::TextDisabled("Direction follows Transform Rotation (local +Z).");
}

static void DrawPointLightEditor(PointLightComponent& light)
{
    ImGui::Checkbox("Enabled", &light.enabled);
    ImGui::ColorEdit3("Color", &light.color.x);
    ImGui::DragFloat("Intensity", &light.intensity, 0.05f, 0.0f, 100.0f);
    ImGui::DragFloat("Falloff Start", &light.falloffStart, 0.1f, 0.0f, 1000.0f);
    ImGui::DragFloat("Falloff End", &light.falloffEnd, 0.1f, 0.0f, 1000.0f);
}

static void DrawSpotLightEditor(SpotLightComponent& light)
{
    ImGui::Checkbox("Enabled", &light.enabled);
    ImGui::ColorEdit3("Color", &light.color.x);
    ImGui::DragFloat("Intensity", &light.intensity, 0.05f, 0.0f, 100.0f);
    ImGui::TextDisabled("Direction follows Transform Rotation (local +Z).");
    ImGui::DragFloat("Falloff Start", &light.falloffStart, 0.1f, 0.0f, 1000.0f);
    ImGui::DragFloat("Falloff End", &light.falloffEnd, 0.1f, 0.0f, 1000.0f);
    ImGui::DragFloat("Spot Power", &light.spotPower, 1.0f, 1.0f, 128.0f);
}

namespace
{
    template<class Component>
    void OfferComponent(entt::registry& registry, entt::entity entity, ImGuiTextFilter& filter, const char* name)
    {
        if (!filter.PassFilter(name))
        {
            return;
        }
        if (ImGui::MenuItem(name, nullptr, false, !registry.all_of<Component>(entity)))
        {
            registry.emplace<Component>(entity);
            if constexpr (std::is_same_v<Component, TransformComponent>)
            {
                registry.get<TransformComponent>(entity) = {{0, 0, 0}, {0, 0, 0}, {1, 1, 1}};
            }
            else if constexpr (std::is_same_v<Component, CameraComponent>)
            {
                auto& camera = registry.get<CameraComponent>(entity);
                camera.fov = 1.0f;
                camera.nearZ = 0.1f;
                camera.farZ = 1000.0f;
                camera.aspectRatio = 1.6f;
            }
        }
    }

    void DrawAnimationComponent(EditorContext& context, entt::entity entity)
    {
        auto& registry = *context.registry;
        auto* animation = registry.try_get<AnimationComponent>(entity);
        if (!animation || !ImGui::CollapsingHeader("Animation", ImGuiTreeNodeFlags_DefaultOpen))
        {
            return;
        }

        const auto* mesh = registry.try_get<MeshComponent>(entity);
        const auto* resource = mesh && mesh->meshID ? &context.resources->GetMesh(mesh->meshID) : nullptr;
        const auto* skeleton = resource ? resource->animation.get() : nullptr;
        if (ImGui::BeginCombo("Playback source", animation->settings.graph.empty() ?
            "Single clip" : "Animation State Machine"))
        {
            if (ImGui::Selectable("Single clip", animation->settings.graph.empty()))
            {
                animation->settings.graph.clear();
                animation->Stop();
            }
            for (const auto& asset : context.resources->GetAssetIndex().Entries())
            {
                if (asset.type == AnimationStateMachine::ResourceType)
                {
                    const auto reference = "uid:" + asset.uid;
                    const auto label = asset.name + "##" + asset.uid;
                    if (ImGui::Selectable(label.c_str(), reference == animation->settings.graph))
                    {
                        animation->settings.graph = reference;
                    }
                }
            }
            ImGui::EndCombo();
        }
        if (!animation->diagnostic.empty())
        {
            ImGui::TextWrapped("%s", animation->diagnostic.c_str());
        }
        if (ImGui::Button("Open Animation State Machine"))
        {
            context.showAnimationGraph = true;
        }
        if (!animation->settings.graph.empty())
        {
            const auto state = animation->CurrentState();
            ImGui::Text("Live state: %.*s", static_cast<int>(state.size()), state.empty() ? "" : state.data());
            ImGui::Checkbox("Play on Start", &animation->settings.playOnStart);
            ImGui::DragFloat("Speed", &animation->settings.speed, 0.05f, 0.0f, 16.0f,
                "%.2fx", ImGuiSliderFlags_AlwaysClamp);
            if (ImGui::Button("Remove Animation"))
            {
                registry.remove<AnimationComponent>(entity);
            }
            return;
        }
        const auto* selected = skeleton ? skeleton->FindClip(animation->settings.clip) : nullptr;
        if (skeleton && !skeleton->clips.empty())
        {
            const char* current = selected ? selected->name.c_str() : "Select a clip";
            if (ImGui::BeginCombo("Clip", current))
            {
                for (const auto& clip : skeleton->clips)
                {
                    if (ImGui::Selectable(clip.name.c_str(), selected == &clip))
                    {
                        animation->SelectClip(clip.name);
                        selected = &clip;
                    }
                    if (selected == &clip)
                    {
                        ImGui::SetItemDefaultFocus();
                    }
                }
                ImGui::EndCombo();
            }
            if (!selected)
            {
                ImGui::TextWrapped("Clip unavailable: %s", animation->settings.clip.c_str());
            }
        }
        else if (resource && resource->state == ResourceState::Loading)
        {
            ImGui::TextDisabled("Loading mesh…");
        }
        else
        {
            ImGui::TextWrapped("Assign a skinned mesh with animation clips.");
        }

        ImGui::Checkbox("Play on Start", &animation->settings.playOnStart);
        ImGui::Checkbox("Loop", &animation->settings.loop);
        ImGui::DragFloat("Speed", &animation->settings.speed, 0.05f, 0.0f, 16.0f, "%.2fx", ImGuiSliderFlags_AlwaysClamp);

        if (selected)
        {
            if (ImGui::Button("Play##Animation"))
            {
                animation->Play();
            }
            ImGui::SameLine();
            if (ImGui::Button("Pause"))
            {
                animation->Pause();
            }
            ImGui::SameLine();
            if (ImGui::Button("Stop"))
            {
                animation->Stop();
            }
            const double start = 0.0;
            double time = animation->time;
            ImGui::BeginDisabled(selected->duration <= 0.0);
            if (ImGui::SliderScalar("Time", ImGuiDataType_Double, &time, &start, &selected->duration, "%.3f s",
                ImGuiSliderFlags_AlwaysClamp))
            {
                animation->Pause();
                animation->Seek(time);
            }
            ImGui::EndDisabled();
            ImGui::Text("Duration %.3f s", selected->duration);
        }
        if (ImGui::Button("Remove Animation"))
        {
            registry.remove<AnimationComponent>(entity);
        }
    }

    void DrawVuoksaEmitter(EditorContext& context, entt::entity entity)
    {
        auto& registry = *context.registry;
        auto* component = registry.try_get<ParticleEmitterComponent>(entity);
        if (!component || !context.engine || !context.resources ||
            !ImGui::CollapsingHeader("VuoksaSystem · Particle Emitter", ImGuiTreeNodeFlags_DefaultOpen))
        {
            return;
        }

        auto& particles = context.engine->GetParticles();
        ImGui::PushID("VuoksaSystem");
        const auto& assets = context.resources->GetAssetIndex().Entries();
        std::string effectName = component->effect.empty() ? "(none)" : component->effect;
        for (const auto& asset : assets)
        {
            if (asset.type == ParticleEffect::ResourceType && component->effect == "uid:" + asset.uid)
            {
                effectName = asset.name;
                break;
            }
        }
        const bool effectCombo = ImGui::BeginCombo("Effect", effectName.c_str());
        if (effectCombo)
        {
            if (ImGui::Selectable("(none)", component->effect.empty()))
            {
                component->effect.clear();
            }
            for (const auto& asset : assets)
            {
                if (asset.type == ParticleEffect::ResourceType)
                {
                    const std::string reference = "uid:" + asset.uid;
                    const std::string label = asset.name + "##" + asset.uid;
                    if (ImGui::Selectable(label.c_str(), component->effect == reference))
                    {
                        component->effect = reference;
                    }
                }
            }
            ImGui::EndCombo();
        }
        if (ImGui::BeginDragDropTarget())
        {
            if (const auto* payload = ImGui::AcceptDragDropPayload("LS_PARTICLE_EFFECT"))
            {
                component->effect = static_cast<const char*>(payload->Data);
            }
            ImGui::EndDragDropTarget();
        }
        ImGui::Checkbox("Enabled", &component->enabled);
        ImGui::SameLine();
        ImGui::Checkbox("Autoplay", &component->autoplay);
        ImGui::DragFloat3("Local offset", &component->offset.x, 0.02f);
        ImGui::DragFloat("Effect scale", &component->scale, 0.02f, 0.01f, 100.0f);
        if (!component->error.empty())
        {
            ImGui::TextWrapped("%s", component->error.c_str());
        }
        ImGui::BeginDisabled(!component->enabled || component->effect.empty());
        if (ImGui::Button("Play"))
        {
            particles.PlayComponent(registry, entity, false);
        }
        ImGui::SameLine();
        if (ImGui::Button("Stop"))
        {
            particles.StopComponent(*component);
        }
        ImGui::SameLine();
        if (ImGui::Button("Restart"))
        {
            particles.PlayComponent(registry, entity, true);
        }
        ImGui::EndDisabled();
        if (ImGui::Button("Remove Particle Emitter"))
        {
            registry.remove<ParticleEmitterComponent>(entity);
        }
        ImGui::PopID();
    }

    void DrawAddComponent(EditorContext& context, entt::entity entity)
    {
        if (ImGui::Button("Add Component"))
        {
            ImGui::OpenPopup("Components");
        }
        if (ImGui::BeginPopup("Components"))
        {
            static ImGuiTextFilter filter;
            filter.Draw("Search");
            auto& registry = *context.registry;
            OfferComponent<TagComponent>(registry, entity, filter, "Tag");
            OfferComponent<TransformComponent>(registry, entity, filter, "Transform");
            OfferComponent<MeshComponent>(registry, entity, filter, "Mesh");
            OfferComponent<MaterialComponent>(registry, entity, filter, "Material");
            OfferComponent<RenderOrderComponent>(registry, entity, filter, "Render Order");
            OfferComponent<CameraComponent>(registry, entity, filter, "Camera");
            OfferComponent<AmbientLightComponent>(registry, entity, filter, "Ambient Light");
            OfferComponent<DirectionalLightComponent>(registry, entity, filter, "Directional Light");
            OfferComponent<PointLightComponent>(registry, entity, filter, "Point Light");
            OfferComponent<SpotLightComponent>(registry, entity, filter, "Spot Light");
            OfferComponent<RigidbodyComponent>(registry, entity, filter, "Rigidbody");
            OfferComponent<ColliderComponent>(registry, entity, filter, "Collider");
            OfferComponent<TerrainComponent>(registry, entity, filter, "Terrain");
            OfferComponent<AnimationComponent>(registry, entity, filter, "Animation");
            OfferComponent<ScriptComponent>(registry, entity, filter, "Lua Script");
            OfferComponent<ParticleEmitterComponent>(registry, entity, filter, "VuoksaSystem Particle Emitter");
            ImGui::EndPopup();
        }
    }
}

static void DrawInspectorPanel(EditorContext& ctx)
{
    if (!ImGui::Begin("Inspector###Inspector", &ctx.showInspector))
    {
        ImGui::End();
        return;
    }

    if (!ctx.registry || ctx.selected == entt::null || !ctx.registry->valid(ctx.selected))
    {
        ImGui::TextWrapped("No selection. Choose an entity in Scene Hierarchy.");
        ImGui::End();
        return;
    }

    if (!Editor_CanEditComponents())
        ImGui::BeginDisabled();

    const auto entity = ctx.selected;
    DrawAddComponent(ctx, entity);
    DrawVuoksaEmitter(ctx, entity);

    if (ctx.registry->all_of<TagComponent>(entity))
    {
        if (ImGui::CollapsingHeader("Tag", ImGuiTreeNodeFlags_DefaultOpen))
        {
            auto& tag = ctx.registry->get<TagComponent>(entity);
            char buf[256] = {};
            strncpy_s(buf, tag.tag.c_str(), sizeof(buf) - 1);
            if (ImGui::InputText("Name", buf, sizeof(buf)))
                tag.tag = buf;
        }
    }

    if (ctx.registry->all_of<TransformComponent>(entity))
    {
        if (ImGui::CollapsingHeader("Transform", ImGuiTreeNodeFlags_DefaultOpen))
        {
            auto& t=ctx.registry->get<TransformComponent>(entity);
            if(ctx.registry->all_of<TerrainComponent>(entity))
            {
                ImGui::DragFloat3("Position",&t.position.x,.1f);
                ImGui::DragFloat3("Scale",&t.scale.x,.01f,.001f,100);
                ImGui::TextDisabled("Terrain rotation is unsupported.");
                if(t.rotation!=glm::vec3(0)&&ImGui::Button("Reset terrain rotation"))t.rotation={0,0,0};
            }
            else DrawTransformEditor(t);
        }
    }

    if (ctx.registry->all_of<MeshComponent>(entity))
    {
        if (ImGui::CollapsingHeader("Mesh", ImGuiTreeNodeFlags_DefaultOpen))
        {
            Editor_DrawMeshComponent(ctx, entity);
            const auto* order = ctx.registry->try_get<RenderOrderComponent>(entity);
            int layer = order ? order->layer : 0;
            if (ImGui::InputInt("Render order", &layer))
            {
                ctx.registry->emplace_or_replace<RenderOrderComponent>(entity, RenderOrderComponent{layer});
            }
            ImGui::SetItemTooltip("Lower layers draw first within the opaque or blended queue. Keep 0 for normal sorting; blended objects sort back to front within each layer.");
        }

        if (!ctx.registry->all_of<MaterialComponent>(entity))
        {
            DrawMaterialEditor(ctx, entity);
        }
    }

    if (ctx.registry->any_of<MeshComponent, MaterialComponent>(entity))
    {
        Editor_DrawMaterialComponent(ctx, entity);
    }
    DrawAnimationComponent(ctx, entity);
    if (auto* order = ctx.registry->try_get<RenderOrderComponent>(entity);
        order && !ctx.registry->all_of<MeshComponent>(entity))
    {
        ImGui::InputInt("Render order", &order->layer);
    }
    if (auto* camera = ctx.registry->try_get<CameraComponent>(entity);
        camera && ImGui::CollapsingHeader("Camera", ImGuiTreeNodeFlags_DefaultOpen))
    {
        ImGui::DragFloat("Field of view (radians)", &camera->fov, 0.01f, 0.1f, 2.9f);
        ImGui::DragFloat("Near plane", &camera->nearZ, 0.01f, 0.001f, std::max(0.001f, camera->farZ - 0.001f));
        ImGui::DragFloat("Far plane", &camera->farZ, 1.0f, camera->nearZ + 0.001f, 100000.0f);
    }

    if (auto* ambient = ctx.registry->try_get<AmbientLightComponent>(entity);
        ambient && ImGui::CollapsingHeader("Ambient Light", ImGuiTreeNodeFlags_DefaultOpen))
    {
        ImGui::PushID("Ambient Light");
        ImGui::Checkbox("Enabled", &ambient->enabled);
        ImGui::ColorEdit3("Color", &ambient->color.x);
        ImGui::DragFloat("Intensity", &ambient->intensity, 0.01f, 0.0f, 10.0f, "%.2f",
            ImGuiSliderFlags_AlwaysClamp);
        ImGui::PopID();
    }

    if (ctx.registry->all_of<DirectionalLightComponent>(entity))
    {
        if (ImGui::CollapsingHeader("Directional Light", ImGuiTreeNodeFlags_DefaultOpen))
            DrawDirectionalLightEditor(ctx.registry->get<DirectionalLightComponent>(entity));
    }

    if (ctx.registry->all_of<PointLightComponent>(entity))
    {
        if (ImGui::CollapsingHeader("Point Light", ImGuiTreeNodeFlags_DefaultOpen))
            DrawPointLightEditor(ctx.registry->get<PointLightComponent>(entity));
    }

    if (ctx.registry->all_of<SpotLightComponent>(entity))
    {
        if (ImGui::CollapsingHeader("Spot Light", ImGuiTreeNodeFlags_DefaultOpen))
            DrawSpotLightEditor(ctx.registry->get<SpotLightComponent>(entity));
    }

    if (ctx.registry->all_of<RigidbodyComponent>(entity))
    {
        if (ImGui::CollapsingHeader("Rigidbody", ImGuiTreeNodeFlags_DefaultOpen))
        {
            auto& rb = ctx.registry->get<RigidbodyComponent>(entity);
            int type = (int)rb.type;
            ImGui::Combo("Type", &type, "Static\0Dynamic\0Kinematic\0\0");
            rb.type = (RigidbodyType)type;
            ImGui::Checkbox("Use Gravity", &rb.useGravity);
            ImGui::Text("Velocity: (%.2f, %.2f, %.2f)", rb.velocity.x, rb.velocity.y, rb.velocity.z);
        }
    }

    if (ctx.registry->all_of<ColliderComponent>(entity))
    {
        if (ImGui::CollapsingHeader("Collider", ImGuiTreeNodeFlags_DefaultOpen))
        {
            auto& col = ctx.registry->get<ColliderComponent>(entity);
            int shape = static_cast<int>(col.type);
            if (ImGui::Combo("Shape", &shape, "Box (AABB)\0Sphere\0\0"))
                col.type = static_cast<ColliderType>(shape);
            ImGui::DragFloat3("Offset", &col.offset.x, 0.05f);
            if (col.type == ColliderType::Sphere)
            {
                ImGui::DragFloat("Radius", &col.radius, 0.05f, 0.01f, 50.0f, "%.3f", ImGuiSliderFlags_AlwaysClamp);
                ImGui::SetItemTooltip("Local radius; world radius uses the largest absolute scale component.");
            }
            else
            {
                ImGui::DragFloat3("Half Extents", &col.halfExtents.x, 0.05f, 0.01f, 50.0f, "%.3f", ImGuiSliderFlags_AlwaysClamp);
                ImGui::SetItemTooltip("Axis-aligned box. Transform rotation does not rotate this collider.");
            }
            ImGui::DragFloat("Restitution", &col.restitution, 0.01f, 0.0f, 1.0f);
            ImGui::DragFloat("Friction", &col.friction, 0.01f, 0.0f, 1.0f);
        }
    }

    Editor_DrawTerrainInspector(ctx,entity);
    if (!Editor_CanEditComponents())
    {
        ImGui::EndDisabled();
        ImGui::TextDisabled("Editing disabled in Play mode.");
    }

    DrawScriptEditor(ctx, entity);
    ImGui::End();
}

void Editor_DrawInspector(EditorContext& ctx)
{
    DrawInspectorPanel(ctx);
}
