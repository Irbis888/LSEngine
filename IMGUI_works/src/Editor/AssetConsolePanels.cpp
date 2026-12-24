#include "AssetBrowserIcons.h"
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
#include <algorithm>
#include <chrono>
#include <cwctype>
#include <filesystem>
#include <set>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>
#include <imgui.h>

namespace
{
    namespace fs = std::filesystem;
    using BrowserClock = std::chrono::steady_clock;

    constexpr const wchar_t* ModelExtensions[] = { L".obj", L".dae", L".fbx", L".gltf", L".glb", L".ply", L".stl", L".3ds" };
    constexpr wchar_t ModelPattern[] = L"*.obj;*.dae;*.fbx;*.gltf;*.glb;*.ply;*.stl;*.3ds";

    struct BrowserEntry
    {
        fs::path relative;
        AssetBrowserKind kind = AssetBrowserKind::BrokenResource;
        std::string path;
        std::string name;
        std::string reference;
        std::string source;
        std::string diagnostic;
    };

    bool IsNamed(const fs::path& path, const wchar_t* name)
    {
        return _wcsicmp(path.c_str(), name) == 0;
    }

    std::wstring PathKey(const fs::path& path)
    {
        auto key = path.lexically_normal().generic_wstring();
        std::transform(key.begin(), key.end(), key.begin(), [](wchar_t character)
        {
            return static_cast<wchar_t>(std::towlower(character));
        });
        return key;
    }

    enum class ContentSection
    {
        Other,
        Assets,
        Scenes,
        Prefabs,
        Scripts
    };

    ContentSection GetContentSection(const fs::path& relativeDirectory)
    {
        auto part = relativeDirectory.begin();
        const auto end = relativeDirectory.end();
        if (part == end)
        {
            return ContentSection::Other;
        }
        if (IsNamed(*part, L"Games"))
        {
            ++part;
            if (part == end || ++part == end)
            {
                return ContentSection::Other;
            }
        }
        if (IsNamed(*part, L"Assets"))
        {
            return ContentSection::Assets;
        }
        if (IsNamed(*part, L"Scenes"))
        {
            return ContentSection::Scenes;
        }
        if (IsNamed(*part, L"Prefabs"))
        {
            return ContentSection::Prefabs;
        }
        if (IsNamed(*part, L"Scripts"))
        {
            return ContentSection::Scripts;
        }
        return ContentSection::Other;
    }

    bool SkipDirectory(const fs::path& relative)
    {
        const auto name = relative.filename();
        for (const wchar_t* reserved : { L"Temp", L"x64", L"x86", L"Win32", L"Debug", L"Release", L"CMakeFiles" })
        {
            if (IsNamed(name, reserved))
            {
                return true;
            }
        }
        return relative.parent_path().empty() &&
            (IsNamed(name, L"Libs") || IsNamed(name, L"dlls") || IsNamed(name, L"Shaders"));
    }

    const char* EntryType(AssetBrowserKind kind)
    {
        switch (kind)
        {
        case AssetBrowserKind::Folder:
            return "Folder";
        case AssetBrowserKind::Material:
            return "Material";
        case AssetBrowserKind::StaticMesh:
            return "Static Mesh";
        case AssetBrowserKind::ModelSource:
            return "Model Source";
        case AssetBrowserKind::Texture:
            return "Texture";
        case AssetBrowserKind::Scene:
            return "Scene";
        case AssetBrowserKind::Prefab:
            return "Prefab";
        case AssetBrowserKind::AnimationGraph:
            return "Animation State Machine";
        case AssetBrowserKind::ParticleEffect:
            return "VuoksaSystem Effect";
        case AssetBrowserKind::Script:
            return "Lua Script";
        case AssetBrowserKind::BrokenResource:
            return "Invalid Resource";
        }
        return "";
    }

    const char* ThumbnailType(AssetBrowserKind kind)
    {
        switch (kind)
        {
        case AssetBrowserKind::Material:
            return "Material";
        case AssetBrowserKind::StaticMesh:
            return "StaticMesh";
        case AssetBrowserKind::Texture:
            return "Texture";
        default:
            return nullptr;
        }
    }

    using IndexedResources = std::unordered_map<fs::path, const ProjectAsset*>;

    bool DescribeFile(const fs::path& file, const IndexedResources& indexed, const std::wstring& startupScene,
        const std::vector<std::wstring>& textureDirectories, BrowserEntry& entry)
    {
        const auto extension = file.extension();
        const auto section = GetContentSection(entry.relative.parent_path());
        const auto indexedResource = indexed.find(file);
        entry.reference = AssetPaths::ToUtf8(entry.relative);
        if (ProjectAssets::IsResource(file))
        {
            try
            {
                const auto resource = indexedResource == indexed.end() ? ProjectAssets::Inspect(file) : *indexedResource->second;
                if (resource.type == "Material")
                {
                    entry.kind = AssetBrowserKind::Material;
                }
                else if (resource.type == "StaticMesh")
                {
                    entry.kind = AssetBrowserKind::StaticMesh;
                }
                else if (resource.type == "Texture")
                {
                    entry.kind = AssetBrowserKind::Texture;
                }
                else if (resource.type == AnimationStateMachine::ResourceType)
                {
                    entry.kind = AssetBrowserKind::AnimationGraph;
                }
                else if (resource.type == ParticleEffect::ResourceType)
                {
                    entry.kind = AssetBrowserKind::ParticleEffect;
                }
                entry.name = resource.name;
                entry.source = resource.source;
                if (indexedResource != indexed.end())
                {
                    entry.reference = "uid:" + resource.uid;
                }
            }
            catch (const std::exception& error)
            {
                entry.diagnostic = error.what();
            }
            return true;
        }
        if (IsNamed(extension, L".lsmaterial"))
        {
            entry.kind = AssetBrowserKind::Material;
            return true;
        }
        if (IsNamed(extension, L".lua") && section == ContentSection::Scripts)
        {
            entry.kind = AssetBrowserKind::Script;
            return true;
        }
        if (IsNamed(extension, L".json") && !IsNamed(file.filename(), L"EditorPlaySnapshot.json"))
        {
            if (section == ContentSection::Scenes || PathKey(entry.relative) == startupScene)
            {
                entry.kind = AssetBrowserKind::Scene;
                return true;
            }
            if (section == ContentSection::Prefabs)
            {
                entry.kind = AssetBrowserKind::Prefab;
                return true;
            }
        }
        if (section == ContentSection::Assets)
        {
            for (const wchar_t* supported : ModelExtensions)
            {
                if (IsNamed(extension, supported))
                {
                    entry.kind = AssetBrowserKind::ModelSource;
                    return true;
                }
            }
        }
        if (Editor_IsTextureAsset(file))
        {
            const auto key = PathKey(entry.relative);
            if (section == ContentSection::Assets ||
                std::any_of(textureDirectories.begin(), textureDirectories.end(), [&](const auto& directory)
                {
                    return key.starts_with(directory);
                }))
            {
                entry.kind = AssetBrowserKind::Texture;
                return true;
            }
        }
        return false;
    }

    struct WatchedDirectory
    {
        fs::path path;
        fs::file_time_type writeTime;
    };

    struct BrowserCatalog
    {
        fs::path root;
        fs::path directory;
        std::vector<BrowserEntry> entries;
        std::vector<WatchedDirectory> watchedDirectories;
        BrowserClock::time_point nextCheck{};
        std::string startupScene;
        bool needsScan = true;

        void Watch(const fs::path& path)
        {
            std::error_code error;
            watchedDirectories.push_back({ path, fs::last_write_time(path, error) });
        }

        void Scan(const ProjectInfo& project, const ProjectAssets& index)
        {
            entries.clear();
            watchedDirectories.clear();
            Watch(root);

            IndexedResources indexed;
            for (const auto& resource : index.Entries())
            {
                indexed.emplace(resource.file, &resource);
            }
            std::vector<std::wstring> textureDirectories;
            for (const auto& configuredDirectory : project.textureSearchPaths)
            {
                const auto path = AssetPaths::Resolve(root, configuredDirectory);
                if (AssetPaths::IsInside(root, path))
                {
                    const auto relative = path.lexically_relative(root);
                    if (!relative.empty() && relative != L".")
                    {
                        auto key = PathKey(relative);
                        if (!key.ends_with(L"/"))
                        {
                            key += L"/";
                        }
                        textureDirectories.push_back(std::move(key));
                    }
                }
            }

            const auto startupKey = PathKey(AssetPaths::FromUtf8(project.startupScene));
            std::unordered_set<std::wstring> registeredSources;
            std::set<fs::path> folders;
            std::error_code error;
            for (fs::recursive_directory_iterator iterator(root, fs::directory_options::skip_permission_denied, error), end;
                iterator != end && !error; iterator.increment(error))
            {
                const auto& file = iterator->path();
                std::error_code entryError;
                const auto status = iterator->symlink_status(entryError);
                if (entryError || fs::is_symlink(status) || file.filename().wstring().starts_with(L"."))
                {
                    iterator.disable_recursion_pending();
                    continue;
                }

                BrowserEntry entry;
                entry.relative = file.lexically_relative(root);
                if (fs::is_directory(status))
                {
                    if (SkipDirectory(entry.relative))
                    {
                        iterator.disable_recursion_pending();
                        continue;
                    }
                    Watch(file);
                    if (GetContentSection(entry.relative) != ContentSection::Other || IsNamed(entry.relative, L"Games"))
                    {
                        folders.insert(entry.relative);
                    }
                }
                else if (fs::is_regular_file(status) && DescribeFile(file, indexed, startupKey, textureDirectories, entry))
                {
                    entry.path = AssetPaths::ToUtf8(entry.relative);
                    if (entry.name.empty())
                    {
                        entry.name = AssetPaths::ToUtf8(file.filename());
                    }
                    if (!entry.source.empty())
                    {
                        registeredSources.insert(PathKey(AssetPaths::FromUtf8(entry.source)));
                    }
                    entries.push_back(std::move(entry));
                }
            }

            std::erase_if(entries, [&](const BrowserEntry& entry)
            {
                const bool rawSource = entry.kind == AssetBrowserKind::ModelSource ||
                    (entry.kind == AssetBrowserKind::Texture && !ProjectAssets::IsResource(entry.relative));
                return rawSource && registeredSources.contains(PathKey(entry.relative));
            });

            for (const auto& entry : entries)
            {
                for (auto parent = entry.relative.parent_path(); !parent.empty(); parent = parent.parent_path())
                {
                    folders.insert(parent);
                }
            }
            for (auto folder = folders.begin(); folder != folders.end(); ++folder)
            {
                for (auto parent = folder->parent_path(); !parent.empty(); parent = parent.parent_path())
                {
                    folders.insert(parent);
                }
            }
            for (const auto& folder : folders)
            {
                BrowserEntry entry;
                entry.relative = folder;
                entry.kind = AssetBrowserKind::Folder;
                entry.path = AssetPaths::ToUtf8(folder);
                entry.name = AssetPaths::ToUtf8(folder.filename());
                entries.push_back(std::move(entry));
            }
            while (!directory.empty() && !folders.contains(directory))
            {
                directory = directory.parent_path();
            }
            std::sort(entries.begin(), entries.end(), [](const auto& left, const auto& right)
            {
                const bool leftFolder = left.kind == AssetBrowserKind::Folder;
                const bool rightFolder = right.kind == AssetBrowserKind::Folder;
                if (leftFolder != rightFolder)
                {
                    return leftFolder;
                }
                if (left.name != right.name)
                {
                    return left.name < right.name;
                }
                return left.relative < right.relative;
            });
        }

        void Update(const EditorContext& context)
        {
            const auto& activeRoot = context.engine->GetAssetRoot();
            const auto& project = context.engine->GetProject();
            if (root != activeRoot)
            {
                root = activeRoot;
                directory.clear();
                needsScan = true;
            }
            const auto now = BrowserClock::now();
            if (!needsScan && now < nextCheck && startupScene == project.startupScene)
            {
                return;
            }
            nextCheck = now + std::chrono::seconds(1);
            const bool directoryChanged = std::any_of(watchedDirectories.begin(), watchedDirectories.end(), [](const auto& watched)
            {
                std::error_code error;
                return fs::last_write_time(watched.path, error) != watched.writeTime;
            });
            if (needsScan || directoryChanged || startupScene != project.startupScene)
            {
                Scan(project, context.resources->GetAssetIndex());
                startupScene = project.startupScene;
                needsScan = false;
            }
        }
    };

    void RegisterModel(EditorContext& context, BrowserCatalog& browser, const fs::path& source)
    {
        const auto reference = context.resources->RegisterAssetSource(source, "StaticMesh");
        browser.needsScan = true;
        Editor_OpenMesh(context, reference);
    }

    bool ActivateEntry(EditorContext& context, BrowserCatalog& browser, const BrowserEntry& entry)
    {
        switch (entry.kind)
        {
        case AssetBrowserKind::Folder:
            browser.directory = entry.relative;
            return true;
        case AssetBrowserKind::StaticMesh:
            Editor_OpenMesh(context, entry.reference);
            break;
        case AssetBrowserKind::Material:
            Editor_OpenMaterial(context, entry.reference);
            break;
        case AssetBrowserKind::AnimationGraph:
            if (context.registry)
            {
                const auto instances = context.registry->view<AnimationComponent>();
                for (const auto entity : instances)
                {
                    if (instances.get<AnimationComponent>(entity).settings.graph == entry.reference)
                    {
                        Editor_SelectEntity(context, entity);
                        context.showAnimationGraph = true;
                        return false;
                    }
                }
            }
            context.statusMessage = "Assign this graph in an entity's Animation inspector to edit it with a mesh.";
            break;
        case AssetBrowserKind::Scene:
            if (Editor_CanEditComponents())
            {
                EditorSceneIO::LoadScene(context, entry.path.c_str());
            }
            break;
        default:
            break;
        }
        return false;
    }

    void DrawAssetBrowser(EditorContext& context)
    {
        static BrowserCatalog browser;
        static ImGuiTextFilter search;

        search.Draw("Search assets");
        ImGui::SameLine();
        if (ImGui::Button("Refresh"))
        {
            Editor_RefreshResources(context);
            browser.needsScan = true;
        }
        browser.Update(context);
        const auto viewDirectory = search.IsActive() ? browser.root : browser.root / browser.directory;
        ImGui::TextDisabled("%s", AssetPaths::ToUtf8(viewDirectory).c_str());
        if (!search.IsActive() && !browser.directory.empty())
        {
            if (ImGui::Button("Up"))
            {
                browser.directory = browser.directory.parent_path();
            }
            ImGui::SameLine();
        }
        if (ImGui::Button("Register model"))
        {
            try
            {
                const auto source = EditorProject::PickOpenFile(L"Choose a model already in the project", browser.root / browser.directory,
                    L"Static models", ModelPattern);
                if (!source.empty())
                {
                    RegisterModel(context, browser, source);
                }
            }
            catch (const std::exception& error)
            {
                context.statusMessage = error.what();
            }
        }

        std::vector<const BrowserEntry*> visible;
        for (const auto& entry : browser.entries)
        {
            if (search.IsActive())
            {
                if (entry.kind == AssetBrowserKind::Folder)
                {
                    continue;
                }
                const auto searchable = entry.name + " " + entry.path + " " + EntryType(entry.kind) + " " + entry.source;
                if (search.PassFilter(searchable.c_str()))
                {
                    visible.push_back(&entry);
                }
            }
            else if (entry.relative.parent_path() == browser.directory)
            {
                visible.push_back(&entry);
            }
        }
        if (visible.empty())
        {
            ImGui::TextDisabled("%s", search.IsActive() ? "No matching assets." : "This folder is empty.");
        }

        constexpr float rowHeight = 40.0f;
        constexpr float iconSize = 23.0f;
        constexpr float previewSize = 36.0f;
        ImGui::PushStyleVar(ImGuiStyleVar_SelectableTextAlign, ImVec2(0, 0.5f));
        ImGuiListClipper clipper;
        clipper.Begin(static_cast<int>(visible.size()), rowHeight + ImGui::GetStyle().ItemSpacing.y);
        bool directoryChanged = false;
        while (!directoryChanged && clipper.Step())
        {
            for (int index = clipper.DisplayStart; index < clipper.DisplayEnd; ++index)
            {
                const auto& entry = *visible[index];
                const auto* thumbnail = ThumbnailType(entry.kind);
                const auto rowOrigin = ImGui::GetCursorScreenPos();
                ImGui::PushID(entry.path.c_str());
                if (thumbnail)
                {
                    ImGui::SetCursorScreenPos(ImVec2(rowOrigin.x + 31, rowOrigin.y));
                    Editor_DrawAssetThumbnail(context, entry.reference, thumbnail, previewSize);
                }
                const float labelOffset = thumbnail ? 77.0f : 31.0f;
                ImGui::SetCursorScreenPos(ImVec2(rowOrigin.x + labelOffset, rowOrigin.y));
                const std::string label = entry.kind == AssetBrowserKind::Folder
                    ? entry.name : entry.name + "  [" + EntryType(entry.kind) + "]";
                ImGui::Selectable(label.c_str(), false, ImGuiSelectableFlags_None, ImVec2(0, rowHeight));
                Editor_DrawAssetBrowserIcon(entry.kind,
                    ImVec2(rowOrigin.x + 2, rowOrigin.y + (rowHeight - iconSize) * 0.5f), iconSize);

                const bool activated = ImGui::IsItemHovered() && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left);
                const auto tooltip = entry.diagnostic.empty()
                    ? (entry.source.empty() ? entry.path : entry.path + "\nSource: " + entry.source)
                    : entry.diagnostic;
                ImGui::SetItemTooltip("%s", tooltip.c_str());
                if ((entry.kind == AssetBrowserKind::StaticMesh || entry.kind == AssetBrowserKind::Material ||
                    entry.kind == AssetBrowserKind::ParticleEffect) &&
                    ImGui::BeginDragDropSource())
                {
                    const auto* payload = entry.kind == AssetBrowserKind::StaticMesh ? "LS_STATIC_MESH" :
                        (entry.kind == AssetBrowserKind::ParticleEffect ? "LS_PARTICLE_EFFECT" : "LS_MATERIAL");
                    ImGui::SetDragDropPayload(payload, entry.reference.c_str(), entry.reference.size() + 1);
                    ImGui::TextUnformatted(label.c_str());
                    ImGui::EndDragDropSource();
                }
                if (ImGui::BeginPopupContextItem())
                {
                    if (entry.kind == AssetBrowserKind::ModelSource && ImGui::MenuItem("Register model"))
                    {
                        try
                        {
                            RegisterModel(context, browser, browser.root / entry.relative);
                        }
                        catch (const std::exception& error)
                        {
                            context.statusMessage = error.what();
                        }
                    }
                    if (entry.kind == AssetBrowserKind::ParticleEffect && Editor_CanEditComponents() &&
                        context.registry && context.registry->valid(context.selected) &&
                        ImGui::MenuItem("Assign VuoksaSystem effect to selection"))
                    {
                        auto* emitter = context.registry->try_get<ParticleEmitterComponent>(context.selected);
                        if (!emitter)
                        {
                            emitter = &context.registry->emplace<ParticleEmitterComponent>(context.selected);
                        }
                        emitter->effect = entry.reference;
                    }
                    if (ImGui::MenuItem("Copy project path"))
                    {
                        ImGui::SetClipboardText(entry.path.c_str());
                    }
                    ImGui::EndPopup();
                }
                ImGui::PopID();
                if (activated && ActivateEntry(context, browser, entry))
                {
                    directoryChanged = true;
                    break;
                }
            }
        }
        clipper.End();
        ImGui::PopStyleVar();
    }
}

void Editor_DrawAssetsAndConsole(EditorContext& context)
{
    if (context.showAssets)
    {
        if (ImGui::Begin("Asset Browser###AssetBrowser", &context.showAssets) && context.engine && context.resources)
        {
            DrawAssetBrowser(context);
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
