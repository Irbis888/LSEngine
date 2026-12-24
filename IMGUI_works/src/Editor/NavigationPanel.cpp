#include "NavigationPanel.h"

#include "EditorProject.h"

#include <AssetPaths.h>
#include <Engine.h>
#include <Navigation/NavigationSystem.h>

#include <imgui.h>
#include <misc/cpp/imgui_stdlib.h>

#include <algorithm>
#include <string>

namespace
{
    using Navigation::Area;
    using Navigation::NavAgentComponent;
    using Navigation::NavMeshFollowerComponent;
    using Navigation::NavMeshRegionComponent;
    using Navigation::NavMeshSourceComponent;
    using Navigation::PathResult;
    using Navigation::PathStatus;

    const char* EntityName(const entt::registry& registry, entt::entity entity)
    {
        const auto* tag = registry.try_get<TagComponent>(entity);
        return tag ? tag->tag.c_str() : "Unnamed entity";
    }

    std::string ProjectPath(const EditorContext& context, const std::filesystem::path& file)
    {
        const auto relative = file.lexically_relative(context.engine->GetAssetRoot());
        if (!relative.empty() && *relative.begin() != "..")
        {
            return AssetPaths::ToUtf8(relative);
        }
        return AssetPaths::ToUtf8(file);
    }

    bool DrawRegionSettings(NavMeshRegionComponent& region)
    {
        bool changed = false;
        changed |= ImGui::DragFloat3("Bounds minimum", &region.boundsMin.x, 0.1f);
        changed |= ImGui::DragFloat3("Bounds maximum", &region.boundsMax.x, 0.1f);
        changed |= ImGui::DragFloat("Cell size", &region.cellSize, 0.01f, 0.01f, 4.0f, "%.3f",
            ImGuiSliderFlags_AlwaysClamp);
        changed |= ImGui::DragFloat("Cell height", &region.cellHeight, 0.01f, 0.01f, 4.0f, "%.3f",
            ImGuiSliderFlags_AlwaysClamp);
        changed |= ImGui::InputScalar("Tile size (voxels)", ImGuiDataType_U32, &region.tileSize);
        changed |= ImGui::DragFloat("Agent radius", &region.agentRadius, 0.01f, 0.0f, 20.0f);
        changed |= ImGui::DragFloat("Agent height", &region.agentHeight, 0.01f, 0.01f, 20.0f);
        changed |= ImGui::DragFloat("Maximum climb", &region.agentMaxClimb, 0.01f, 0.0f, 10.0f);
        changed |= ImGui::DragFloat("Maximum slope", &region.agentMaxSlope, 0.1f, 0.0f, 89.0f);
        if (ImGui::TreeNode("Advanced bake settings"))
        {
            changed |= ImGui::DragFloat("Minimum region size", &region.regionMinSize, 0.1f, 0.0f, 1000.0f);
            changed |= ImGui::DragFloat("Merged region size", &region.regionMergeSize, 0.1f, 0.0f, 1000.0f);
            changed |= ImGui::DragFloat("Maximum edge length", &region.edgeMaxLength, 0.1f, 0.0f, 1000.0f);
            changed |= ImGui::DragFloat("Edge simplification error", &region.edgeMaxError, 0.01f, 0.0f, 10.0f);
            changed |= ImGui::InputScalar("Vertices per polygon", ImGuiDataType_U32, &region.verticesPerPolygon);
            changed |= ImGui::DragFloat("Detail sample distance", &region.detailSampleDistance, 0.1f, 0.0f, 100.0f);
            changed |= ImGui::DragFloat("Detail sample error", &region.detailSampleMaxError, 0.01f, 0.0f, 10.0f);
            changed |= ImGui::InputScalar("Query node pool", ImGuiDataType_U32, &region.queryNodePoolSize);
            changed |= ImGui::InputScalar("Revision", ImGuiDataType_U64, &region.revision);
            ImGui::TreePop();
        }
        if (ImGui::TreeNode("Default area costs"))
        {
            for (size_t index = 0; index < region.areaCosts.size(); ++index)
            {
                ImGui::PushID(static_cast<int>(index));
                if (index == static_cast<size_t>(Area::Walkable))
                {
                    changed |= ImGui::DragFloat("Walkable", &region.areaCosts[index], 0.05f, 0.01f, 100.0f);
                }
                else if (index == static_cast<size_t>(Area::Water))
                {
                    changed |= ImGui::DragFloat("Water", &region.areaCosts[index], 0.05f, 0.01f, 100.0f);
                }
                else
                {
                    changed |= ImGui::DragFloat("Cost", &region.areaCosts[index], 0.05f, 0.01f, 100.0f);
                }
                ImGui::PopID();
            }
            ImGui::TreePop();
        }
        return changed;
    }

    void DrawAreaFilters(NavAgentComponent& agent)
    {
        for (size_t index = 0; index < Navigation::AreaCount; ++index)
        {
            ImGui::PushID(static_cast<int>(index));
            const uint16_t flag = static_cast<uint16_t>(1u << index);
            bool allowed = (agent.allowedAreas & flag) != 0;
            std::string label = index == static_cast<size_t>(Area::Walkable) ? "Walkable"
                : index == static_cast<size_t>(Area::Water) ? "Water" : "Area " + std::to_string(index);
            if (ImGui::Checkbox(label.c_str(), &allowed))
            {
                agent.allowedAreas = allowed
                    ? static_cast<uint16_t>(agent.allowedAreas | flag)
                    : static_cast<uint16_t>(agent.allowedAreas & ~flag);
            }
            ImGui::SameLine();
            ImGui::SetNextItemWidth(100.0f);
            ImGui::DragFloat("Cost", &agent.areaCosts[index], 0.05f, 0.01f, 100.0f);
            ImGui::PopID();
        }
    }

    const char* StatusName(PathStatus status)
    {
        switch (status)
        {
        case PathStatus::Pending:
            return "Pending";
        case PathStatus::Complete:
            return "Complete";
        case PathStatus::Partial:
            return "Partial";
        case PathStatus::Failed:
            return "Failed";
        case PathStatus::Cancelled:
            return "Cancelled";
        }
        return "Unknown";
    }

    void DrawSourceInspector(EditorContext& context, entt::entity entity)
    {
        auto* source = context.registry->try_get<NavMeshSourceComponent>(entity);
        if (!source || !ImGui::CollapsingHeader("Navigation Source", ImGuiTreeNodeFlags_DefaultOpen))
        {
            return;
        }
        ImGui::PushID("Navigation Source");
        ImGui::Checkbox("Included in bake", &source->included);
        int selection = source->area == Area::Walkable ? 0 : source->area == Area::Water ? 1 : 2;
        if (ImGui::Combo("Area", &selection, "Walkable\0Water\0Custom\0"))
        {
            source->area = selection == 0 ? Area::Walkable : selection == 1 ? Area::Water : Area::Custom;
        }
        if (selection == 2)
        {
            int area = static_cast<int>(source->area);
            if (ImGui::DragInt("Custom area ID", &area, 0.1f, 3, 15, "%d", ImGuiSliderFlags_AlwaysClamp))
            {
                source->area = static_cast<Area>(area);
            }
        }
        if (!context.registry->all_of<MeshComponent>(entity))
        {
            ImGui::TextDisabled("Add MeshComponent for this source to contribute geometry.");
        }
        if (ImGui::Button("Remove Navigation Source"))
        {
            context.registry->remove<NavMeshSourceComponent>(entity);
        }
        ImGui::PopID();
    }

    void DrawAgentInspector(EditorContext& context, entt::entity entity)
    {
        auto* agent = context.registry->try_get<NavAgentComponent>(entity);
        if (!agent || !ImGui::CollapsingHeader("Navigation Agent", ImGuiTreeNodeFlags_DefaultOpen))
        {
            return;
        }
        ImGui::PushID("Navigation Agent");
        ImGui::DragFloat("Radius", &agent->radius, 0.01f, 0.0f, 20.0f);
        ImGui::DragFloat("Height", &agent->height, 0.01f, 0.01f, 20.0f);
        ImGui::DragFloat3("Destination", &agent->destination.x, 0.05f);
        ImGui::Checkbox("Has destination", &agent->hasDestination);
        ImGui::DragFloat3("Projection search extents", &agent->searchExtents.x, 0.05f, 0.01f, 100.0f);
        ImGui::InputScalar("Maximum corridor polygons", ImGuiDataType_U32, &agent->maxPathPolygons);
        ImGui::InputScalar("Maximum path points", ImGuiDataType_U32, &agent->maxStraightPathPoints);
        if (ImGui::TreeNode("Area filters and costs"))
        {
            DrawAreaFilters(*agent);
            ImGui::TreePop();
        }
        if (ImGui::Button("Remove Navigation Agent"))
        {
            context.registry->remove<NavAgentComponent>(entity);
        }
        ImGui::PopID();
    }

    void DrawFollowerInspector(EditorContext& context, entt::entity entity)
    {
        auto* follower = context.registry->try_get<NavMeshFollowerComponent>(entity);
        if (!follower || !ImGui::CollapsingHeader("Navigation Follower", ImGuiTreeNodeFlags_DefaultOpen))
        {
            return;
        }
        ImGui::PushID("Navigation Follower");
        ImGui::Checkbox("Enabled", &follower->enabled);
        ImGui::DragFloat("Ground offset", &follower->groundOffset, 0.01f, 0.0f, 10.0f);
        ImGui::DragFloat("Speed", &follower->speed, 0.05f, 0.01f, 100.0f);
        ImGui::DragFloat("Acceleration", &follower->acceleration, 0.1f, 0.01f, 1000.0f);
        ImGui::DragFloat("Stopping distance", &follower->stoppingDistance, 0.01f, 0.0f, 10.0f);
        ImGui::DragFloat("Waypoint tolerance", &follower->waypointTolerance, 0.01f, 0.001f, 10.0f);
        ImGui::DragFloat("Turn speed", &follower->turnSpeed, 0.1f, 0.01f, 100.0f);
        ImGui::DragFloat("Turn tolerance", &follower->turnTolerance, 0.01f, 0.0f, 3.14f);
        const auto* body = context.registry->try_get<RigidbodyComponent>(entity);
        if (body && body->IsDynamic())
        {
            ImGui::TextWrapped("Dynamic rigidbody detected: follower movement is disabled.");
        }
        if (ImGui::Button("Remove Navigation Follower"))
        {
            context.registry->remove<NavMeshFollowerComponent>(entity);
        }
        ImGui::PopID();
    }
}

void Editor_DrawNavigationInspector(EditorContext& context, entt::entity entity)
{
    DrawSourceInspector(context, entity);
    DrawAgentInspector(context, entity);
    DrawFollowerInspector(context, entity);
}

void Editor_DrawNavigation(EditorContext& context)
{
    if (!context.engine || !context.registry)
    {
        return;
    }
    auto& navigation = context.engine->GetNavigation();
    if (!ImGui::Begin("Navigation###Navigation", &context.showNavigation))
    {
        ImGui::End();
        return;
    }
    auto& registry = *context.registry;
    static entt::entity selectedRegion = entt::null;
    static uint64_t generation = 0;
    if (generation != context.engine->GetSceneGeneration())
    {
        selectedRegion = entt::null;
        generation = context.engine->GetSceneGeneration();
    }
    if (registry.valid(context.selected) && registry.all_of<NavMeshRegionComponent>(context.selected))
    {
        selectedRegion = context.selected;
    }
    if (!registry.valid(selectedRegion) || !registry.all_of<NavMeshRegionComponent>(selectedRegion))
    {
        selectedRegion = entt::null;
        for (const auto entity : registry.view<NavMeshRegionComponent>())
        {
            selectedRegion = entity;
            break;
        }
    }
    if (selectedRegion == entt::null)
    {
        ImGui::TextWrapped("No navigation region in this scene.");
        ImGui::BeginDisabled(!Editor_CanEditComponents());
        if (ImGui::Button("Create Navigation Region"))
        {
            const auto entity = registry.create();
            registry.emplace<TagComponent>(entity).tag = "Navigation Region";
            registry.emplace<TransformComponent>(entity);
            registry.emplace<NavMeshRegionComponent>(entity);
            selectedRegion = entity;
            context.selected = entity;
        }
        ImGui::EndDisabled();
        ImGui::End();
        return;
    }
    if (ImGui::BeginCombo("Region", EntityName(registry, selectedRegion)))
    {
        for (const auto entity : registry.view<NavMeshRegionComponent>())
        {
            if (ImGui::Selectable(EntityName(registry, entity), entity == selectedRegion))
            {
                selectedRegion = entity;
            }
        }
        ImGui::EndCombo();
    }
    auto& region = registry.get<NavMeshRegionComponent>(selectedRegion);
    ImGui::BeginDisabled(!Editor_CanEditComponents() || navigation.IsBakeActive());
    if (DrawRegionSettings(region))
    {
        ++region.revision;
    }
    ImGui::InputText("Asset path", &region.assetPath);
    if (ImGui::Button("Browse asset"))
    {
        const auto file = EditorProject::PickSaveFile(L"Navigation asset",
            context.engine->GetAssetRoot() / L"Assets/Navigation", L"Main.lsnavmesh",
            L"Navigation mesh (*.lsnavmesh)", L"*.lsnavmesh", L"lsnavmesh");
        if (!file.empty())
        {
            region.assetPath = ProjectPath(context, file);
            ++region.revision;
        }
    }
    ImGui::EndDisabled();

    const bool active = navigation.IsBakeActive();
    ImGui::BeginDisabled(active || context.engine->IsSceneLoading() || !Editor_CanEditComponents());
    if (ImGui::Button("Bake"))
    {
        if (!navigation.BeginBake(registry, context.engine->GetSceneGeneration()))
        {
            context.statusMessage = navigation.GetLastError();
        }
        else
        {
            context.statusMessage = "Navigation bake started";
        }
    }
    ImGui::EndDisabled();
    ImGui::SameLine();
    ImGui::BeginDisabled(!active);
    if (ImGui::Button("Cancel"))
    {
        navigation.CancelBake();
    }
    ImGui::EndDisabled();
    ImGui::SameLine();
    ImGui::BeginDisabled(active || !navigation.HasNavMesh());
    if (ImGui::Button("Save"))
    {
        std::string error;
        context.statusMessage = navigation.SaveAsset(AssetPaths::FromUtf8(region.assetPath), error)
            ? "Navigation asset saved: " + region.assetPath : error;
    }
    ImGui::EndDisabled();
    ImGui::SameLine();
    ImGui::BeginDisabled(active);
    if (ImGui::Button("Load"))
    {
        std::string error;
        if (navigation.LoadAsset(AssetPaths::FromUtf8(region.assetPath), error))
        {
            if (const auto* settings = navigation.GetRegionSettings())
            {
                region = *settings;
            }
            context.statusMessage = "Navigation asset loaded: " + region.assetPath;
        }
        else
        {
            context.statusMessage = error;
        }
    }
    ImGui::EndDisabled();

    const auto progress = navigation.GetBakeProgress();
    if (progress.totalTiles > 0)
    {
        const float fraction = static_cast<float>(progress.completedTiles) /
            static_cast<float>(std::max<size_t>(progress.totalTiles, 1));
        ImGui::ProgressBar(fraction, ImVec2(-1.0f, 0.0f));
        ImGui::Text("Tiles: %zu built, %zu published / %zu | %.3f s", progress.completedTiles,
            progress.publishedTiles, progress.totalTiles, progress.elapsedSeconds);
    }
    if (!progress.error.empty())
    {
        ImGui::TextWrapped("%s", progress.error.c_str());
    }
    else if (!navigation.GetLastError().empty())
    {
        ImGui::TextWrapped("%s", navigation.GetLastError().c_str());
    }
    ImGui::Text("NavMesh: %s", navigation.HasNavMesh() ? "ready" : "not available");

    if (ImGui::CollapsingHeader("Debug display", ImGuiTreeNodeFlags_DefaultOpen))
    {
        auto& options = navigation.GetDebugOptions();
        ImGui::Checkbox("Enabled", &options.enabled);
        ImGui::Checkbox("Polygons", &options.showPolygons);
        ImGui::Checkbox("Tile bounds", &options.showTileBounds);
        ImGui::Checkbox("Selected source meshes", &options.showSources);
        ImGui::Checkbox("Polygon corridor", &options.showCorridor);
        ImGui::Checkbox("Smoothed path", &options.showPath);
        ImGui::Checkbox("Projection errors", &options.showProjectionErrors);
    }

    entt::entity agentEntity = entt::null;
    if (registry.valid(context.selected) && registry.all_of<NavAgentComponent>(context.selected))
    {
        agentEntity = context.selected;
    }
    else
    {
        for (const auto entity : registry.view<NavAgentComponent>())
        {
            agentEntity = entity;
            break;
        }
    }
    if (agentEntity != entt::null && ImGui::CollapsingHeader("Agent path preview", ImGuiTreeNodeFlags_DefaultOpen))
    {
        auto& agent = registry.get<NavAgentComponent>(agentEntity);
        ImGui::Text("Agent: %s", EntityName(registry, agentEntity));
        ImGui::DragFloat3("Preview destination", &agent.destination.x, 0.05f);
        ImGui::Checkbox("Has destination##preview", &agent.hasDestination);
        if (ImGui::Button("Request path"))
        {
            agent.hasDestination = true;
            if (navigation.RequestPath(registry, agentEntity) == 0)
            {
                context.statusMessage = navigation.GetLastError();
            }
        }
        ImGui::SameLine();
        if (ImGui::Button("Cancel path"))
        {
            navigation.Cancel(agentEntity);
        }
        const PathResult* path = navigation.GetPath(agentEntity);
        if (path)
        {
            ImGui::Text("Status: %s | corridor: %zu | path: %zu", StatusName(path->status),
                path->corridor.size(), path->waypoints.size());
            if (!path->error.empty())
            {
                ImGui::TextWrapped("%s", path->error.c_str());
            }
        }
        if (ImGui::TreeNode("Preview area filters"))
        {
            DrawAreaFilters(agent);
            ImGui::TreePop();
        }
    }
    ImGui::End();
}
