#include "MeshEditor.h"
#include "EditorContext.h"
#include "TextureThumbnails.h"
#include "ThumbnailManager.h"
#include <AssetPaths.h>
#include <Engine.h>
#include <SceneSerializer.h>
#include <algorithm>
#include <cmath>
#include <cctype>
#include <cstring>

namespace
{
    struct MeshAssignment
    {
        MeshID mesh;
        SceneSerializer::MeshDescription source;
    };

    struct Viewer
    {
        std::string reference;
        std::string name;
        std::filesystem::path file;
        std::string source;
        MeshPreview preview;
        std::vector<std::string> slots;
        std::string error;
        int selectedSlot = 0;
        bool open = false;
        bool isolate = false;
    };

    Viewer viewer;
    constexpr const char* primitives[] = {"cube", "sphere", "plane"};

    bool Matches(std::string name, std::string filter)
    {
        const auto lower = [](unsigned char character) { return static_cast<char>(std::tolower(character)); };
        std::transform(name.begin(), name.end(), name.begin(), lower);
        std::transform(filter.begin(), filter.end(), filter.begin(), lower);
        return name.find(filter) != std::string::npos;
    }

    SceneSerializer::MeshDescription DescribeMesh(ResourceManager& resources, const std::string& reference)
    {
        SceneSerializer::MeshDescription source;
        if (reference.starts_with("builtin:"))
        {
            source.source = "primitive";
            source.primitive = reference.substr(8);
            if (std::find(std::begin(primitives), std::end(primitives), source.primitive) == std::end(primitives))
            {
                throw std::runtime_error("Unknown primitive " + source.primitive);
            }
        }
        else
        {
            source.source = "asset";
            source.path = resources.PersistentAssetReference(reference, "StaticMesh");
        }
        return source;
    }

    void RequestAssignment(EditorContext& context, entt::entity entity, const std::string& reference)
    {
        auto& component = context.registry->get_or_emplace<MeshComponent>(entity);
        context.registry->remove<MeshAssignment>(entity);
        try
        {
            auto description = DescribeMesh(*context.resources, reference);
            const MeshID mesh = SceneSerializer::RequestMesh(*context.resources, description);
            component.error.clear();
            context.registry->emplace<MeshAssignment>(entity, MeshAssignment{mesh, std::move(description)});
        }
        catch (const std::exception& error)
        {
            component.error = error.what();
        }
    }

    void UseMaterial(ResourceManager& resources, const std::string& reference)
    {
        try
        {
            const auto slot = static_cast<size_t>(viewer.selectedSlot);
            viewer.slots.at(slot) = resources.PersistentAssetReference(reference, "Material");
            viewer.preview.materials.at(slot) = resources.LoadMaterialAsset(reference);
            viewer.error.clear();
        }
        catch (const std::exception& error)
        {
            viewer.error = error.what();
        }
    }

    void ResetSlots(ResourceManager& resources, size_t count)
    {
        if (!viewer.file.empty())
        {
            viewer.slots = resources.ReadMeshDefaults(viewer.reference);
        }
        viewer.slots.resize(count);
        viewer.preview.materials.assign(count, 0);
    }
}

void Editor_RequestMeshAssignment(EditorContext& context, entt::entity entity, const std::string& reference)
{
    if (Editor_CanEditComponents() && context.registry->valid(entity))
    {
        RequestAssignment(context, entity, reference);
    }
}

void Editor_RefreshResources(EditorContext& context)
{
    context.resources->RefreshAssetIndex();
}

void Editor_PumpMeshAssignments(EditorContext& context)
{
    if (!context.registry || !context.resources || !context.engine)
    {
        return;
    }
    std::vector<entt::entity> completed;
    for (auto entity : context.registry->view<MeshAssignment, MeshComponent>())
    {
        auto& pending = context.registry->get<MeshAssignment>(entity);
        const auto& mesh = context.resources->GetMesh(pending.mesh);
        auto& component = context.registry->get<MeshComponent>(entity);
        if (mesh.state == ResourceState::Failed)
        {
            component.error = mesh.error;
            completed.push_back(entity);
        }
        else if (mesh.state == ResourceState::Ready || mesh.isPrimitive)
        {
            component.meshID = pending.mesh;
            component.inlineMaterial = 0;
            component.error.clear();
            context.registry->emplace_or_replace<MeshSourceComponent>(entity, MeshSourceComponent{std::move(pending.source)});
            completed.push_back(entity);
        }
        else if (mesh.state == ResourceState::CpuReady)
        {
            context.engine->GetRenderer().QueueMeshUpload(pending.mesh);
        }
    }
    for (auto entity : completed)
    {
        context.registry->remove<MeshAssignment>(entity);
    }
}

void Editor_OpenMesh(EditorContext& context, const std::string& reference)
{
    viewer = {};
    viewer.open = true;
    viewer.reference = reference;
    viewer.name = reference;
    try
    {
        const auto source = DescribeMesh(*context.resources, reference);
        viewer.preview.mesh = SceneSerializer::RequestMesh(*context.resources, source);
        if (source.source == "asset")
        {
            viewer.file = context.resources->ResolveProjectAsset(source.path, "StaticMesh");
            viewer.name = ProjectAssets::Inspect(viewer.file).name;
            viewer.source = context.resources->ReadMeshSource(source.path);
        }
        else
        {
            viewer.name = source.primitive;
        }
        ImGui::SetWindowFocus("Mesh Viewer###MeshViewer");
    }
    catch (const std::exception& error)
    {
        viewer.error = error.what();
    }
}

void Editor_DrawMeshComponent(EditorContext& context, entt::entity entity)
{
    auto& mesh = context.registry->get<MeshComponent>(entity);
    const auto* source = context.registry->try_get<MeshSourceComponent>(entity);
    std::string reference;
    std::string name = mesh.meshID ? "Runtime mesh" : "None";
    if (source)
    {
        if (source->mesh.source == "primitive")
        {
            reference = "builtin:" + source->mesh.primitive;
            name = source->mesh.primitive;
        }
        else if (source->mesh.source == "asset")
        {
            reference = source->mesh.path;
            try
            {
                name = ProjectAssets::Inspect(context.resources->ResolveProjectAsset(reference, "StaticMesh")).name;
            }
            catch (const std::exception& error)
            {
                mesh.error = error.what();
            }
        }
        else
        {
            name = source->mesh.path;
        }
    }
    if (!reference.empty())
    {
        Editor_DrawAssetThumbnail(context, reference, "StaticMesh");
    }
    ImGui::Selectable(name.c_str());
    if (ImGui::BeginDragDropTarget())
    {
        if (const auto* payload = ImGui::AcceptDragDropPayload("LS_STATIC_MESH"))
        {
            RequestAssignment(context, entity, static_cast<const char*>(payload->Data));
        }
        ImGui::EndDragDropTarget();
    }
    if (ImGui::Button("Choose"))
    {
        Editor_RefreshResources(context);
        ImGui::OpenPopup("Choose mesh");
    }
    ImGui::SetItemTooltip("Changing the mesh keeps the entity Material Component. Inline material settings belong to the old mesh.");
    ImGui::SameLine();
    ImGui::BeginDisabled(reference.empty());
    if (ImGui::Button("Open"))
    {
        Editor_OpenMesh(context, reference);
    }
    ImGui::EndDisabled();
    ImGui::SameLine();
    if (ImGui::Button("Clear"))
    {
        context.registry->remove<MeshAssignment, MeshSourceComponent>(entity);
        mesh = {};
    }
    if (context.registry->all_of<MeshAssignment>(entity))
    {
        ImGui::TextDisabled("Loading replacement mesh...");
    }
    if (!mesh.error.empty())
    {
        ImGui::TextWrapped("%s", mesh.error.c_str());
    }
    if (ImGui::BeginPopup("Choose mesh"))
    {
        static char filter[256]{};
        ImGui::InputTextWithHint("##MeshFilter", "Search meshes", filter, sizeof(filter));
        if (ImGui::BeginChild("Mesh choices", ImVec2(430, 360)))
        {
            const char* primitiveNames[] = {"Cube", "Sphere", "Plane"};
            for (size_t index = 0; index < std::size(primitives); ++index)
            {
                if (Matches(primitiveNames[index], filter) && ImGui::Selectable(primitiveNames[index]))
                {
                    RequestAssignment(context, entity, std::string("builtin:") + primitives[index]);
                    ImGui::CloseCurrentPopup();
                }
            }
            std::vector<const ProjectAsset*> matches;
            for (const auto& asset : context.resources->GetAssetIndex().Entries())
            {
                if (asset.type == "StaticMesh" && Matches(asset.name, filter))
                {
                    matches.push_back(&asset);
                }
            }
            ImGuiListClipper clipper;
            clipper.Begin(static_cast<int>(matches.size()), 64 + ImGui::GetStyle().ItemSpacing.y);
            while (clipper.Step())
            {
                for (int index = clipper.DisplayStart; index < clipper.DisplayEnd; ++index)
                {
                    const auto& asset = *matches[index];
                    const auto identifier = "uid:" + asset.uid;
                    ImGui::PushID(index);
                    Editor_DrawAssetThumbnail(context, identifier, asset.type);
                    ImGui::SameLine();
                    if (ImGui::Selectable(asset.name.c_str(), false, 0, ImVec2(0, 64)))
                    {
                        RequestAssignment(context, entity, identifier);
                        ImGui::CloseCurrentPopup();
                    }
                    ImGui::SetItemTooltip("%s", AssetPaths::ToUtf8(asset.file).c_str());
                    ImGui::PopID();
                }
            }
        }
        ImGui::EndChild();
        ImGui::EndPopup();
    }
}

void Editor_DrawMeshViewer(EditorContext& context)
{
    context.meshPreview = {};
    if (!viewer.open)
    {
        return;
    }
    ImGui::SetNextWindowSize(ImVec2(850, 560), ImGuiCond_FirstUseEver);
    if (ImGui::Begin("Mesh Viewer###MeshViewer", &viewer.open))
    {
        ImGui::TextUnformatted(viewer.name.c_str());
        if (!viewer.file.empty())
        {
            ImGui::TextWrapped("%s", AssetPaths::ToUtf8(viewer.file).c_str());
            ImGui::TextWrapped("Source %s", viewer.source.c_str());
        }
        if (viewer.preview.mesh)
        {
            auto& resources = *context.resources;
            const auto& mesh = resources.GetMesh(viewer.preview.mesh);
            if (mesh.state == ResourceState::Failed)
            {
                ImGui::TextWrapped("%s", mesh.error.c_str());
            }
            else if (mesh.state == ResourceState::Loading)
            {
                ImGui::TextDisabled("Loading mesh...");
            }
            else
            {
                if (viewer.slots.size() != mesh.submeshes.size())
                {
                    ResetSlots(resources, mesh.submeshes.size());
                }
                int mode = static_cast<int>(viewer.preview.mode);
                if (ImGui::Combo("Mode", &mode, "Lit\0Unlit\0Wireframe\0"))
                {
                    viewer.preview.mode = static_cast<MeshPreviewMode>(mode);
                }
                if (ImGui::Button("Frame All"))
                {
                    viewer.preview.zoom = 1;
                }
                ImGui::SameLine();
                if (ImGui::Button("Reset camera"))
                {
                    viewer.preview.yaw = 0;
                    viewer.preview.pitch = 0.16f;
                    viewer.preview.zoom = 1;
                }
                const auto available = ImGui::GetContentRegionAvail();
                const float size = std::clamp(std::min(available.x * 0.56f, available.y), 100.0f, 512.0f);
                const auto texture = context.engine->GetRenderer().MeshPreviewTexture();
                ImGui::Image(ImTextureID(texture), ImVec2(size, size));
                if (ImGui::IsItemHovered())
                {
                    const auto& input = ImGui::GetIO();
                    if (ImGui::IsMouseDragging(ImGuiMouseButton_Left))
                    {
                        viewer.preview.yaw -= input.MouseDelta.x * 0.012f;
                        viewer.preview.pitch = std::clamp(viewer.preview.pitch + input.MouseDelta.y * 0.012f, -1.45f, 1.45f);
                    }
                    viewer.preview.zoom = std::clamp(viewer.preview.zoom * std::exp(-input.MouseWheel * 0.15f), 0.4f, 12.0f);
                }
                viewer.preview.isolatedSubmesh = viewer.isolate ? viewer.selectedSlot : -1;
                context.meshPreview = viewer.preview;
                ImGui::SameLine();
                if (ImGui::BeginChild("Mesh details", ImVec2(0, size)))
                {
                    const auto& vertices = mesh.GetVertices();
                    ImGui::Text("Vertices %zu | Triangles %zu", vertices.size(), mesh.GetIndices().size() / 3);
                    if (!vertices.empty())
                    {
                        glm::vec3 minimum = vertices.front().Position;
                        glm::vec3 maximum = minimum;
                        for (const auto& vertex : vertices)
                        {
                            minimum = glm::min(minimum, vertex.Position);
                            maximum = glm::max(maximum, vertex.Position);
                        }
                        const auto extent = maximum - minimum;
                        ImGui::Text("Dimensions %.3g x %.3g x %.3g", extent.x, extent.y, extent.z);
                    }
                    for (size_t index = 0; index < mesh.submeshes.size(); ++index)
                    {
                        const auto& submesh = mesh.submeshes[index];
                        const MaterialID trial = viewer.preview.materials[index];
                        const std::string label = std::to_string(index + 1) + " | " +
                            (submesh.name.empty() ? "" : submesh.name + " | ") +
                            resources.GetMaterial(trial ? trial : submesh.material).name + " | " +
                            std::to_string(submesh.indexCount / 3) + " triangles";
                        ImGui::PushID(static_cast<int>(index));
                        if (ImGui::Selectable(label.c_str(), viewer.selectedSlot == index))
                        {
                            viewer.selectedSlot = static_cast<int>(index);
                        }
                        if (ImGui::BeginDragDropTarget())
                        {
                            if (const auto* payload = ImGui::AcceptDragDropPayload("LS_MATERIAL"))
                            {
                                viewer.selectedSlot = static_cast<int>(index);
                                UseMaterial(resources, static_cast<const char*>(payload->Data));
                            }
                            ImGui::EndDragDropTarget();
                        }
                        ImGui::PopID();
                    }
                    ImGui::Checkbox("Isolate slot", &viewer.isolate);
                    if (!mesh.submeshes.empty() && !viewer.file.empty() && ImGui::Button("Use imported material"))
                    {
                        const size_t slot = static_cast<size_t>(viewer.selectedSlot);
                        viewer.slots[slot].clear();
                        viewer.preview.materials[slot] = mesh.submeshes[slot].importedMaterial;
                    }
                    if (ImGui::Button("Try material") && !mesh.submeshes.empty())
                    {
                        ImGui::OpenPopup("Material choices");
                    }
                    if (ImGui::BeginPopup("Material choices"))
                    {
                        static char filter[256]{};
                        ImGui::InputTextWithHint("##MaterialFilter", "Search materials", filter, sizeof(filter));
                        for (const auto& asset : resources.GetAssetIndex().Entries())
                        {
                            if (asset.type == "Material" && Matches(asset.name, filter))
                            {
                                ImGui::PushID(asset.uid.c_str());
                                if (ImGui::Selectable(asset.name.c_str()))
                                {
                                    UseMaterial(resources, "uid:" + asset.uid);
                                    ImGui::CloseCurrentPopup();
                                }
                                ImGui::PopID();
                            }
                        }
                        ImGui::EndPopup();
                    }
                    if (ImGui::Button("Reset"))
                    {
                        ResetSlots(resources, mesh.submeshes.size());
                    }
                    ImGui::SameLine();
                    ImGui::BeginDisabled(viewer.file.empty());
                    if (ImGui::Button("Save defaults"))
                    {
                        try
                        {
                            resources.SaveMeshDefaults(viewer.reference, viewer.slots);
                            viewer.error.clear();
                        }
                        catch (const std::exception& error)
                        {
                            viewer.error = error.what();
                        }
                    }
                    ImGui::EndDisabled();
                }
                ImGui::EndChild();
            }
        }
        if (!viewer.error.empty())
        {
            ImGui::TextWrapped("%s", viewer.error.c_str());
        }
    }
    ImGui::End();
}
