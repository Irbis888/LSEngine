#include "MeshEditor.h"
#include "ThumbnailManager.h"
#include "EditorContext.h"
#include "EditorSceneIO.h"
#include "EditorProject.h"
#include "MaterialEditor.h"
#include "TextureThumbnails.h"
#include <Engine.h>
#include <AssetPaths.h>
#include <ScriptSystem.h>
#include <ScriptComponent.h>
#include <filesystem>
#include <vector>
#include <algorithm>
#include <imgui.h>

void Editor_DrawAssetsAndConsole(EditorContext& context)
{
    if (context.showAssets)
    {
        if (ImGui::Begin("Asset Browser###AssetBrowser", &context.showAssets) && context.engine)
        {
            static std::filesystem::path relativeDirectory;
            static ImGuiTextFilter search;
            search.Draw("Search resources");
            ImGui::SameLine();
            if (ImGui::Button("Refresh"))
            {
                Editor_RefreshResources(context);
            }
            const auto root = context.engine->GetAssetRoot();
            ImGui::TextDisabled("%s", AssetPaths::ToUtf8(root / relativeDirectory).c_str());
            if (!relativeDirectory.empty() && ImGui::Button("Up"))
            {
                relativeDirectory = relativeDirectory.parent_path();
            }
            ImGui::SameLine();
            if (ImGui::Button("Register model"))
            {
                try
                {
                    const auto source = EditorProject::PickOpenFile(L"Choose a model already in the project", root / relativeDirectory,
                        L"Static models", L"*.obj;*.dae;*.fbx;*.gltf;*.glb;*.ply;*.stl;*.3ds");
                    if (!source.empty())
                    {
                        Editor_OpenMesh(context, context.resources->RegisterAssetSource(source, "StaticMesh"));
                    }
                }
                catch (const std::exception& error)
                {
                    context.statusMessage = error.what();
                }
            }
            std::error_code error;
            std::vector<std::filesystem::directory_entry> entries;
            for (const auto& entry : std::filesystem::directory_iterator(root / relativeDirectory, error))
            {
                if (!entry.path().filename().wstring().starts_with(L".") && !entry.is_symlink())
                {
                    entries.push_back(entry);
                }
            }
            if (search.IsActive())
            {
                entries.clear();
                for (const auto& asset : context.resources->GetAssetIndex().Entries())
                {
                    const auto path = AssetPaths::ToUtf8(asset.file);
                    if (search.PassFilter(asset.name.c_str()) || search.PassFilter(path.c_str()))
                    {
                        entries.emplace_back(asset.file);
                    }
                }
            }
            std::sort(entries.begin(), entries.end(), [](const auto& left, const auto& right)
            {
                if (left.is_directory() != right.is_directory())
                {
                    return left.is_directory();
                }
                return left.path().filename() < right.path().filename();
            });
            if (entries.empty())
            {
                ImGui::TextDisabled("This folder is empty.");
            }
            ImGuiListClipper clipper;
            clipper.Begin(static_cast<int>(entries.size()), 72.0f + ImGui::GetStyle().ItemSpacing.y);
            bool directoryChanged = false;
            while (!directoryChanged && clipper.Step())
            {
                for (int entryIndex = clipper.DisplayStart; entryIndex < clipper.DisplayEnd; ++entryIndex)
                {
                    const auto& entry = entries[entryIndex];
                    const auto relativePath = entry.path().lexically_relative(root);
                    const auto path = AssetPaths::ToUtf8(relativePath);
                    std::optional<ProjectAsset> resource;
                    std::string diagnostic;
                    if (ProjectAssets::IsResource(entry.path()))
                    {
                        try
                        {
                            resource = ProjectAssets::Inspect(entry.path());
                        }
                        catch (const std::exception& error)
                        {
                            diagnostic = error.what();
                        }
                    }
                    const std::string label = resource ? resource->name + "  [" + resource->type + "]" :
                        (entry.is_directory() ? "[Folder] " : "") + AssetPaths::ToUtf8(entry.path().filename());
                    const std::string reference = resource ? "uid:" + resource->uid : path;
                    ImGui::PushID(entryIndex);
                    const ImVec2 rowOrigin = ImGui::GetCursorScreenPos();
                    if (resource)
                    {
                        Editor_DrawAssetThumbnail(context, reference, resource->type);
                    }
                    else if (!entry.is_directory() && Editor_IsTextureAsset(entry.path()))
                    {
                        Editor_DrawAssetThumbnail(context, path, "Texture");
                    }
                    ImGui::SetCursorScreenPos(ImVec2(rowOrigin.x + 76, rowOrigin.y));
                    ImGui::Selectable(label.c_str(), false, ImGuiSelectableFlags_None, ImVec2(0, 72));
                    ImGui::SetItemTooltip("%s", diagnostic.empty() ? path.c_str() : diagnostic.c_str());
                    if (resource && (resource->type == "StaticMesh" || resource->type == "Material") &&
                        ImGui::BeginDragDropSource())
                    {
                        const auto* payload = resource->type == "StaticMesh" ? "LS_STATIC_MESH" : "LS_MATERIAL";
                        ImGui::SetDragDropPayload(payload, reference.c_str(), reference.size() + 1);
                        ImGui::TextUnformatted(label.c_str());
                        ImGui::EndDragDropSource();
                    }
                    ImGui::PopID();
                    if (ImGui::IsItemHovered() && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left))
                    {
                        if (entry.is_directory())
                        {
                            relativeDirectory = relativePath;
                            directoryChanged = true;
                            break;
                        }
                        if (resource && resource->type == "StaticMesh")
                        {
                            Editor_OpenMesh(context, reference);
                        }
                        else if (resource && resource->type == "Material")
                        {
                            Editor_OpenMaterial(context, reference);
                        }
                        else if (_wcsicmp(entry.path().extension().c_str(), L".lsmaterial") == 0)
                        {
                            Editor_OpenMaterial(context, path);
                        }
                        else if (entry.path().extension() == L".json" && path.find("Scenes/") != std::string::npos && Editor_CanEditComponents())
                        {
                            EditorSceneIO::LoadScene(context, path.c_str());
                        }
                    }
                }
            }
        }
        ImGui::End();
    }
    if (context.showConsole)
    {
        if (ImGui::Begin("Console###Console", &context.showConsole))
        {
            static std::vector<std::string> messages;
            static std::string previousMessage;
            if (ImGui::Button("Clear"))
            {
                messages.clear();
            }
            if (!context.statusMessage.empty() && context.statusMessage != previousMessage)
            {
                messages.push_back(context.statusMessage);
                previousMessage = context.statusMessage;
                if (messages.size() > 256)
                {
                    messages.erase(messages.begin());
                }
            }
            for (const auto& message : messages)
            {
                ImGui::TextWrapped("%s", message.c_str());
            }
            if (context.engine && context.registry)
            {
                const auto& error = context.engine->GetSceneLoadProgress().error;
                if (!error.empty())
                {
                    ImGui::TextWrapped("Scene: %s", error.c_str());
                }
                for (auto entity : context.registry->view<ScriptComponent>())
                {
                    const auto scriptError = context.engine->GetScripts().GetError(entity);
                    if (!scriptError.empty())
                    {
                        ImGui::TextWrapped("Lua: %s", scriptError.c_str());
                    }
                }
            }
            if (messages.empty())
            {
                ImGui::TextDisabled("No editor messages.");
            }
        }
        ImGui::End();
    }
}
