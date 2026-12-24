#include <Engine.h>
#include <ScriptSystem.h>
#include "EditorContext.h"
#include "EditorProject.h"
#include "MeshEditor.h"

#include <imgui.h>
#include <Commons.h>
#include <unordered_set>
#include <string>
#include <vector>
#include <Terrain.h>
#include <SceneUI.h>

static std::string EntityLabel(entt::registry& reg, entt::entity entity)
{
    if (reg.all_of<TagComponent>(entity))
    {
        const auto& tag = reg.get<TagComponent>(entity);
        if (!tag.tag.empty())
            return tag.tag;
    }

    if (reg.all_of<CameraComponent>(entity))
        return "Camera";
    if (reg.all_of<AmbientLightComponent>(entity))
    {
        return "Ambient Light";
    }
    if (reg.all_of<DirectionalLightComponent>(entity))
        return "Directional Light";
    if (reg.all_of<PointLightComponent>(entity))
        return "Point Light";
    if (reg.all_of<SpotLightComponent>(entity))
        return "Spot Light";

    return "Entity " + std::to_string((uint32_t)entity);
}

static void CollectEntities(entt::registry& reg, std::vector<entt::entity>& out)
{
    std::unordered_set<entt::entity> seen;

    auto addView = [&](auto view)
    {
        for (auto entity : view)
        {
            if (reg.valid(entity))
                seen.insert(entity);
        }
    };

    addView(reg.view<TagComponent>());
    addView(reg.view<TransformComponent>());
    addView(reg.view<MeshComponent>());
    addView(reg.view<CameraComponent>());
    addView(reg.view<AmbientLightComponent>());
    addView(reg.view<DirectionalLightComponent>());
    addView(reg.view<PointLightComponent>());
    addView(reg.view<SpotLightComponent>());
    addView(reg.view<RigidbodyComponent>());
    addView(reg.view<ColliderComponent>());

    out.assign(seen.begin(), seen.end());
}

static void DrawHierarchyPanel(EditorContext& ctx)
{
    if (!ImGui::Begin("Scene Hierarchy###SceneHierarchy", &ctx.showHierarchy))
    {
        ImGui::End();
        return;
    }

    ImGui::TextDisabled("Click a row to select.");

    if (!ctx.registry)
    {
        ImGui::Text("No registry bound.");
        ImGui::End();
        return;
    }

    std::vector<entt::entity> entities;
    CollectEntities(*ctx.registry, entities);

    ImGui::Text("Entities: %zu", entities.size());

    const bool canCreatePrimitive = Editor_CanEditComponents() && ctx.resources;
    if (!canCreatePrimitive)
        ImGui::BeginDisabled();
    if (ImGui::Button("+ Create Entity"))
    {
        const auto entity = ctx.registry->create();
        ctx.registry->emplace<TagComponent>(entity, TagComponent{"Entity"});
        ctx.registry->emplace<TransformComponent>(entity, TransformComponent{{0, 0, 0}, {0, 0, 0}, {1, 1, 1}});
        Editor_SelectEntity(ctx, entity);
    }
    if (ImGui::Button("+ Create Primitive..."))
        ctx.showPrimitiveCreator = true;
    if (ImGui::Button("+ Create UI..."))
    {
        ImGui::OpenPopup("Create UI");
    }
    if (ImGui::BeginPopup("Create UI"))
    {
        for (const auto* type : {"Canvas", "UIImage", "UIButton", "UIText", "RectTransform"})
        {
            if (!ImGui::MenuItem(type))
            {
                continue;
            }
            const auto entity = ctx.registry->create();
            ctx.registry->emplace<TagComponent>(entity, type);
            ctx.registry->emplace<TransformComponent>(entity, glm::vec3(0), glm::vec3(0), glm::vec3(1));
            auto& rect = ctx.registry->emplace<RectTransformComponent>(entity);
            rect.id = ProjectAssets::NewUID();
            const std::string_view kind(type);
            if (kind == "Canvas")
            {
                ctx.registry->emplace<CanvasComponent>(entity);
            }
            else
            {
                if (ctx.registry->valid(ctx.selected))
                {
                    if (const auto* parent = ctx.registry->try_get<RectTransformComponent>(ctx.selected))
                    {
                        rect.parent = parent->id;
                    }
                }
                if (kind == "UIImage")
                {
                    ctx.registry->emplace<UIImageComponent>(entity);
                }
                else if (kind == "UIButton")
                {
                    ctx.registry->emplace<UIButtonComponent>(entity);
                }
                else if (kind == "UIText")
                {
                    ctx.registry->emplace<UITextComponent>(entity);
                }
            }
            Editor_SelectEntity(ctx, entity);
        }
        ImGui::EndPopup();
    }
    ImGui::SetItemTooltip("Create a plane, cube, or sphere mesh.");
    if(ImGui::Button("+ Create Terrain"))
    {
        auto e=ctx.registry->create();ctx.registry->emplace<TagComponent>(e,"Terrain");
        ctx.registry->emplace<TransformComponent>(e,glm::vec3(0),glm::vec3(0),glm::vec3(1));
        ctx.registry->emplace<TerrainComponent>(e);ctx.selected=e;
    }
    if (!canCreatePrimitive)
        ImGui::EndDisabled();

    ImGui::Separator();

    entt::entity pendingDelete = entt::null;
    for (auto entity : entities)
    {
        const bool selected = ctx.selected == entity;
        const std::string label = EntityLabel(*ctx.registry, entity);

        ImGui::PushID(static_cast<int>(entt::to_integral(entity)));
        if (ImGui::Selectable(label.c_str(), selected))
        {
            Editor_SelectEntity(ctx, entity);
        }
        if (Editor_CanEditComponents() && ImGui::BeginDragDropTarget())
        {
            if (const auto* payload = ImGui::AcceptDragDropPayload("LS_STATIC_MESH"))
            {
                Editor_RequestMeshAssignment(ctx, entity, static_cast<const char*>(payload->Data));
                Editor_SelectEntity(ctx, entity);
            }
            ImGui::EndDragDropTarget();
        }
        if (ImGui::BeginPopupContextItem("Entity actions"))
        {
            const bool canSavePrefab = Editor_CanEditComponents() && ctx.engine &&
                ctx.registry->all_of<TagComponent, TransformComponent>(entity);
            if (ImGui::MenuItem("Save as Prefab...", nullptr, false, canSavePrefab))
            {
                EditorProject::SavePrefabWithDialog(ctx, entity);
            }
            if (Editor_CanEditComponents() && ImGui::MenuItem("Delete Entity"))
            {
                pendingDelete = entity;
            }
            ImGui::EndPopup();
        }
        ImGui::PopID();
    }

    if (Editor_CanEditComponents() && ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows) &&
        !ImGui::GetIO().WantTextInput && ImGui::IsKeyPressed(ImGuiKey_Delete, false))
    {
        pendingDelete = ctx.selected;
    }
    if (pendingDelete != entt::null && ctx.registry->valid(pendingDelete))
    {
        ctx.engine->GetScripts().DestroyEntity(pendingDelete);
        Editor_SelectEntity(ctx, ctx.selected == pendingDelete ? entt::null : ctx.selected);
    }
    ImGui::End();
}

void Editor_DrawHierarchy(EditorContext& ctx)
{
    DrawHierarchyPanel(ctx);
}
