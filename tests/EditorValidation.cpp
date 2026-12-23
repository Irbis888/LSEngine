#include "EditorValidation.h"
#include <Engine.h>
#include <AssetPaths.h>
#include <TerrainSystem.h>
#include <ResourceManager.h>
#include <Editor/EditorContext.h>
#include <Editor/EditorLayout.h>
#include <Editor/MaterialEditor.h>
#include <Editor/MeshEditor.h>
#include <Editor/ThumbnailManager.h>
#include <Editor/TextureThumbnails.h>
#include <SceneSerializer.h>
#include <ScriptSystem.h>
#include <Editor/EditorPlayWindow.h>
#include <Editor/EditorSceneIO.h>
#include <imgui_internal.h>
#include <d3d12sdklayers.h>
#include <fstream>
#include <iostream>
#include <stdexcept>

namespace
{
    void Check(bool valid, const char* message)
    {
        if (!valid)
        {
            throw std::runtime_error(message);
        }
    }

    entt::entity Find(entt::registry& registry, const char* name)
    {
        for (auto entity : registry.view<TagComponent>())
        {
            if (registry.get<TagComponent>(entity).tag == name)
            {
                return entity;
            }
        }
        throw std::runtime_error(std::string("Missing test entity: ") + name);
    }

    void Pick(EditorContext& context, float normalizedX, float normalizedY)
    {
        auto& viewport = context.viewport;
        const uint64_t request = ++viewport.selectionRevision;
        viewport.pendingPick = request;
        context.engine->GetRenderer().RequestViewportPick(
            uint32_t(normalizedX * viewport.width), uint32_t(normalizedY * viewport.height),
            request, context.engine->GetSceneGeneration());
    }

    void PickWorld(EditorContext& context, const glm::vec3& worldPosition)
    {
        const float tangent = std::tan(1.05f * 0.5f);
        const float distance = worldPosition.z + 12;
        const float aspect = float(context.viewport.width) / context.viewport.height;
        Pick(context, 0.5f + worldPosition.x / (2 * distance * tangent * aspect),
            0.5f - worldPosition.y / (2 * distance * tangent));
    }
    void CheckDebugLayer(D3DRenderAdapter& renderer)
    {
        ComPtr<ID3D12InfoQueue> queue;
        if (FAILED(renderer.GetImGuiBindings().Device->QueryInterface(IID_PPV_ARGS(&queue))))
        {
            return;
        }
        for (UINT64 index = 0; index < queue->GetNumStoredMessages(); ++index)
        {
            SIZE_T bytes = 0;
            queue->GetMessage(index, nullptr, &bytes);
            std::vector<char> storage(bytes);
            auto* message = reinterpret_cast<D3D12_MESSAGE*>(storage.data());
            queue->GetMessage(index, message, &bytes);
            Check(message->Severity != D3D12_MESSAGE_SEVERITY_ERROR &&
                message->Severity != D3D12_MESSAGE_SEVERITY_CORRUPTION, message->pDescription);
        }
    }

}

void EditorValidation::Tick(Engine& engine, D3DRenderAdapter& renderer)
{
    Check(++totalFrames < 2500, "Editor validation timed out");
    auto& context = *Editor_GetContext();
    auto& registry = engine.GetRegistry();
    CaptureCompleted(renderer);
    if (engine.IsSceneLoading())
    {
        return;
    }
    Check(engine.GetSceneLoadProgress().error.empty(), "Scene loading failed");
    if (renderStateTest)
    {
        CheckRenderStates(engine, renderer);
        return;
    }
    if (materialTest)
    {
        CheckMaterials(engine, renderer);
        return;
    }
    if (preview && GetEnvironmentVariableW(L"LSENGINE_TEST_ANIMATION", nullptr, 0) != 0)
    {
        CheckAnimation(engine, renderer);
        return;
    }
    if (preview && GetEnvironmentVariableW(L"LSENGINE_TEST_ANIMATION_GRAPH", nullptr, 0) != 0)
    {
        CheckAnimationGraph(engine, renderer);
        return;
    }
    if (preview && GetEnvironmentVariableW(L"LSENGINE_TEST_ZAK_CLICK", nullptr, 0) != 0)
    {
        CheckZakClickMove(engine, renderer);
        return;
    }
    if (preview && GetEnvironmentVariableW(L"LSENGINE_TEST_ZAK_ANIMATION_ACCEPTANCE", nullptr, 0) != 0)
    {
        CheckZakAnimationAcceptance(engine, renderer);
        return;
    }
    if (preview)
    {
        wchar_t viewerResource[4096]{};
        if (GetEnvironmentVariableW(L"LSENGINE_TEST_MESH_VIEWER", viewerResource, 4096) && !engine.IsStandalone())
        {
            const std::string resource = AssetPaths::ToUtf8(viewerResource);
            if (frames == 0)
            {
                Editor_OpenMesh(context, resource);
            }
            if (ImGui::Begin("Mesh thumbnail verification"))
            {
                Editor_DrawAssetThumbnail(context, resource, "StaticMesh");
            }
            ImGui::End();
            if (frames > 30 && context.meshPreview.mesh)
            {
                context.meshPreview.yaw = 0.35f;
                context.meshPreview.zoom = 0.9f;
                context.meshPreview.mode = frames < 70 ? MeshPreviewMode::Wireframe :
                    (frames < 110 ? MeshPreviewMode::Unlit : MeshPreviewMode::Lit);
            }
            wchar_t assignmentTest[2]{};
            if (GetEnvironmentVariableW(L"LSENGINE_TEST_ASSET_OPERATIONS", assignmentTest, 2))
            {
                auto& resources = engine.GetResources();
                if (frames == 20)
                {
                    expected = registry.create();
                    registry.emplace<TagComponent>(expected, TagComponent{"Mesh assignment fixture"});
                    registry.emplace<TransformComponent>(expected, TransformComponent{{0, 0, 0}, {0, 0, 0}, {1, 1, 1}});
                    registry.emplace<ColliderComponent>(expected);
                    Editor_RequestMeshAssignment(context, expected, "builtin:cube");
                }
                else if (frames == 23)
                {
                    Check(registry.get<MeshSourceComponent>(expected).mesh.primitive == "cube", "Cube assignment failed");
                    Editor_RequestMeshAssignment(context, expected, resource);
                }
                else if (frames == 60)
                {
                    Check(registry.get<MeshComponent>(expected).meshID == resources.LoadStaticMesh(resource),
                        "Imported assignment failed");
                    Check(registry.all_of<ColliderComponent>(expected), "Mesh assignment changed the collider");
                    const auto file = engine.GetAssetRoot() / "Scenes/AssignmentSnapshot.json";
                    SceneSerializer::Save(engine.GetWorld(), AssetPaths::ToUtf8(file), engine.GetAssetRoot());
                    const auto saved = SceneSerializer::Read(AssetPaths::ToUtf8(file));
                    const auto entity = std::find_if(saved.entities.begin(), saved.entities.end(), [](const auto& description)
                    {
                        return description.tag == "Mesh assignment fixture";
                    });
                    Check(entity != saved.entities.end() && entity->mesh && entity->mesh->path == resource && entity->collider,
                        "Assignment lost its portable reference or related component");
                    Editor_RequestMeshAssignment(context, expected, resource);
                    Editor_RequestMeshAssignment(context, expected, "builtin:cube");
                }
                else if (frames == 63)
                {
                    Check(registry.get<MeshSourceComponent>(expected).mesh.primitive == "cube", "Older selection replaced the last assignment");
                    Editor_RequestMeshAssignment(context, expected, resource);
                    engine.GetScripts().DestroyEntity(expected);
                    Editor_SelectEntity(context, entt::null);
                }
                else if (frames == 66)
                {
                    Check(!registry.valid(expected), "An entity scheduled for a mesh assignment was not removed");
                    const auto file = engine.GetAssetRoot() / "Scenes/AfterDelete.json";
                    SceneSerializer::Save(engine.GetWorld(), AssetPaths::ToUtf8(file), engine.GetAssetRoot());
                    const auto saved = SceneSerializer::Read(AssetPaths::ToUtf8(file));
                    Check(std::none_of(saved.entities.begin(), saved.entities.end(), [](const auto& description)
                    {
                        return description.tag == "Mesh assignment fixture";
                    }), "Deleted entity survived scene serialization");
                    std::cout << "MESH_ASSIGNMENT_PASS cube -> imported -> cube, portable save, deletion" << std::endl;
                }
                else if (frames == 125)
                {
                    const auto mesh = resources.LoadStaticMesh(resource);
                    const auto previous = resources.ReadMeshDefaults(resource);
                    const auto count = resources.GetMesh(mesh).submeshes.size();
                    const auto path = engine.GetAssetRoot() / "Assets/Trial.lsres";
                    MaterialDesc description;
                    description.name = "Slot trial";
                    description.color = {1, 0, 0};
                    resources.SaveMaterialAsset(AssetPaths::ToUtf8(path), description);
                    const auto material = resources.PersistentAssetReference(AssetPaths::ToUtf8(path), "Material");
                    const auto original = resources.GetMesh(mesh).submeshes.front().material;
                    context.meshPreview.materials.assign(count, 0);
                    context.meshPreview.materials.front() = resources.LoadMaterialAsset(material);
                    Check(resources.GetMesh(mesh).submeshes.front().material == original, "Trial changed the shared default material");
                    auto slots = previous;
                    slots.resize(count);
                    slots.front() = material;
                    resources.SaveMeshDefaults(resource, slots);
                    Check(resources.LoadStaticMesh(resource) == mesh && resources.ReadMeshDefaults(resource) == slots &&
                        resources.GetMesh(mesh).submeshes.front().material == context.meshPreview.materials.front(),
                        "Saved slot was not applied to the cached mesh");
                    slots = previous;
                    slots.resize(count);
                    resources.SaveMeshDefaults(resource, slots);
                    Check(resources.GetMesh(mesh).submeshes.front().material == original, "Restored slot did not recover the original material");
                    std::cout << "MESH_SLOT_PASS local trial, save defaults, restore" << std::endl;
                }
            }
            if (frames == 149)
            {
                const MeshID mesh = engine.GetResources().LoadStaticMesh(resource);
                Check(context.meshPreview.mesh == mesh && renderer.mMeshPreview != nullptr,
                    "Viewer did not render the same geometry as the resource cache");
                Check(renderer.mGeometries.contains(mesh), "Viewer did not use an uploaded mesh");
                size_t entities = 0;
                for (const auto entity : registry.view<MeshComponent>())
                {
                    if (registry.get<MeshComponent>(entity).meshID == mesh)
                    {
                        ++entities;
                    }
                }
                const size_t uploaded = renderer.mGeometries.count(mesh);
                std::cout << "MESH_VIEWER_PASS entities=" << entities << " gpu_meshes=" << uploaded << std::endl;
                const auto cached = std::count_if(renderer.mThumbnailSlots.begin(), renderer.mThumbnailSlots.end(),
                    [](const auto& slot) { return slot.texture != nullptr; });
                Check(cached > 0, "Mesh thumbnail did not reach GPU residency");
                std::cout << "MESH_THUMBNAIL_PASS resident=" << cached << std::endl;
            }
        }
        wchar_t thumbnailDirectory[32768]{};
        if (GetEnvironmentVariableW(L"LSENGINE_TEST_THUMBNAILS", thumbnailDirectory, 32768))
        {
            static std::vector<TextureID> thumbnails;
            if (thumbnails.empty())
            {
                for (const auto& entry : std::filesystem::directory_iterator(thumbnailDirectory))
                {
                    if (Editor_IsTextureAsset(entry.path()))
                    {
                        thumbnails.push_back(engine.GetResources().LoadTexture(entry.path().wstring()));
                    }
                }
            }
            ImGui::SetNextWindowSize(ImVec2(640, 480), ImGuiCond_FirstUseEver);
            if (ImGui::Begin("Texture thumbnails validation"))
            {
                ImGui::BeginTable("Thumbnails", 4);
                for (TextureID textureID : thumbnails)
                {
                    ImGui::TableNextColumn();
                    ImGui::PushID(static_cast<int>(textureID));
                    Editor_DrawTextureThumbnail(context, {}, textureID);
                    const auto filename = AssetPaths::ToUtf8(AssetPaths::FromUtf8(engine.GetResources().GetTexture(textureID).name).filename());
                    ImGui::TextUnformatted(filename.c_str());
                    ImGui::PopID();
                }
                ImGui::EndTable();
            }
            ImGui::End();
            if (frames >= 149)
            {
                for (TextureID textureID : thumbnails)
                {
                    Check(renderer.TexturePreview(textureID) != 0, "Texture thumbnail did not become available");
                }
                Check(!thumbnails.empty(), "Thumbnail validation folder was empty");
            }
        }
        if (stage == 0 && ++frames >= 150)
        {
            output = std::filesystem::temp_directory_path() / ("LSEditorPreview-" + std::to_string(GetCurrentProcessId()));
            std::filesystem::create_directories(output);
            for (auto entity : registry.view<MeshComponent, TransformComponent>())
            {
                Editor_SelectEntity(context, entity);
                break;
            }
            stage = 1;
        }
        else if (stage == 1)
        {
            CheckDebugLayer(renderer);
            std::cout << "EDITOR_PREVIEW_PASS " << AssetPaths::ToUtf8(output / "editor.bmp") << std::endl;
            PostQuitMessage(0);
            stage = 10;
        }
        return;
    }
    if (stage == 0)
    {
        if (++frames < 30)
        {
            return;
        }
        Check(context.viewport.visible, "Viewport is not visible at startup");
        for (const char* name : {"Scene Hierarchy###SceneHierarchy", "Inspector###Inspector", "Viewport###Viewport", "Asset Browser###AssetBrowser", "Console###Console"})
        {
            const auto* window = ImGui::FindWindowByName(name);
            Check(window && window->DockId != 0, "Default panel was not docked");
        }
        uint32_t pixelX = 0;
        uint32_t pixelY = 0;
        const auto& viewport = context.viewport;
        Check(viewport.ScreenToPixel(ImVec2((viewport.imageMinimum.x + viewport.imageMaximum.x) * 0.5f,
            (viewport.imageMinimum.y + viewport.imageMaximum.y) * 0.5f), pixelX, pixelY), "Viewport center mapping failed");
        Check(pixelX == viewport.width / 2 && pixelY == viewport.height / 2, "Viewport pixel scaling failed");
        Check(!viewport.ScreenToPixel(ImVec2(viewport.imageMinimum.x - 1, viewport.imageMinimum.y), pixelX, pixelY), "Outside viewport accepted");
        output = engine.GetAssetRoot() / "ValidationOutput";
        std::filesystem::create_directories(output);
        expected = Find(registry, "Ближняя сфера");
        Pick(context, 0.5f, 0.5f);
        stage = 1;
        frames = 0;
    }
    else if (stage == 1)
    {
        if (context.viewport.pendingPick)
        {
            return;
        }
        Check(context.selected == expected, "Nearest visible mesh picking failed");
        std::cout << "EDITOR_PICK_NEAREST_PASS" << std::endl;
        PickWorld(context, glm::vec3(-4.5f, 0, 1));
        expected = Find(registry, "Submeshes");
        stage = 20;
    }
    else if (stage == 20)
    {
        if (context.viewport.pendingPick)
        {
            return;
        }
        Check(context.selected == expected, "First submesh did not select its owner");
        PickWorld(context, glm::vec3(-3.5f, 0, 1));
        stage = 21;
    }
    else if (stage == 21)
    {
        if (context.viewport.pendingPick)
        {
            return;
        }
        Check(context.selected == expected, "Second submesh did not select its owner");
        PickWorld(context, glm::vec3(1.8f, 1.8f, 0));
        stage = 22;
    }
    else if (stage == 22)
    {
        if (context.viewport.pendingPick)
        {
            return;
        }
        Check(context.selected == entt::null, "Sphere bounding-box corner was incorrectly selected");
        Pick(context, 0.5f, 0.9f);
        expected = Find(registry, "Terrain");
        stage = 23;
    }
    else if (stage == 23)
    {
        if (context.viewport.pendingPick)
        {
            return;
        }
        Check(context.selected == expected, "Displaced terrain picking failed");
        std::cout << "EDITOR_PICK_SUBMESH_TRIANGLE_TERRAIN_PASS" << std::endl;
        Pick(context, 0.02f, 0.02f);
        stage = 2;
    }
    else if (stage == 2)
    {
        if (context.viewport.pendingPick)
        {
            return;
        }
        Check(context.selected == entt::null, "Empty viewport did not clear selection");
        Pick(context, 0.5f, 0.5f);
        Editor_SelectEntity(context, Find(registry, "Дальняя сфера"));
        expected = context.selected;
        stage = 3;
        frames = 0;
    }
    else if (stage == 3)
    {
        if (++frames < 8)
        {
            return;
        }
        Check(context.selected == expected, "Old pick overwrote Hierarchy selection");
        Pick(context, 0.5f, 0.5f);
        stage = 4;
        frames = 0;
    }
    else if (stage == 4)
    {
        if (++frames < 8)
        {
            return;
        }
        Check(context.selected == expected, "Deleted entity pick changed selection");
        context.showViewport = false;
        stage = 5;
        frames = 0;
    }
    else if (stage == 5)
    {
        if (++frames < 3)
        {
            return;
        }
        Check(!context.viewport.visible, "Closed viewport still renders");
        context.showViewport = true;
        context.showInspector = false;
        EditorLayout::Save(context);
        context.showInspector = true;
        EditorLayout::Reset(context);
        stage = 6;
        frames = 0;
    }
    else if (stage == 6)
    {
        // Exercise the renderer's resize retirement while normal frames keep running.
        renderer.ResizeEditorViewport(350 + frames * 3, 220 + frames);
        if (++frames < 25)
        {
            return;
        }
        std::string error;
        const auto path = AssetPaths::ToUtf8(output / L"Сцена-проверка.json");
        Check(engine.SaveScene(path, error), "Cyrillic scene save failed");
        Pick(context, 0.5f, 0.5f);
        Check(engine.LoadScene(path, error), "Cyrillic scene reload failed");
        stage = 7;
        frames = 0;
    }
    else if (stage == 7)
    {
        if (++frames < 15)
        {
            return;
        }
        Check(context.selected == entt::null, "Old-scene pick changed selection");
        Check(Find(registry, "Дальняя сфера") != entt::null, "Cyrillic name did not round trip");
        Check(EditorPlayWindow::Start(context), "Separate Play window failed to start");
        stage = 8;
        frames = 0;
    }
    else if (stage == 8)
    {
        if (++frames < 90)
        {
            return;
        }
        Check(EditorPlayWindow::IsRunning(), "Separate Play window closed unexpectedly");
        EditorPlayWindow::Stop(context);
        stage = 9;
        frames = 0;
    }
    else if (stage == 9)
    {
        if (++frames < 30 || EditorPlayWindow::IsRunning())
        {
            return;
        }
        CheckDebugLayer(renderer);
        std::cout << "EDITOR_SMOKE_PASS: docking, viewport, MRT depth picking, empty/background, stale selection/deletion/scene, resize retirement, Cyrillic, separate Play; layout=" << EditorLayout::SettingsDirectory() << std::endl;
        PostQuitMessage(0);
        stage = 10;
    }
}

void EditorValidation::CheckZakClickMove(Engine& engine, D3DRenderAdapter& renderer)
{
    auto& registry = engine.GetRegistry();
    const auto zak = Find(registry, "Zak - Player");
    const auto otherZak = Find(registry, "Zak - Walk");
    auto& animation = registry.get<AnimationComponent>(zak);
    if (!animation.graph.asset || animation.palette.empty())
    {
        return;
    }
    const auto initial = registry.get<TransformComponent>(zak);
    const auto otherPosition = registry.get<TransformComponent>(otherZak).position;
    const auto camera = Find(registry, "Camera");
    const auto view = registry.get<TransformComponent>(camera);
    const auto fov = registry.get<CameraComponent>(camera).fov;
    const auto field = registry.get<TransformComponent>(Find(registry, "Ground"));
    std::string error;
    if (!engine.SetAnimationDemoSimulation(true, error))
    {
        throw std::runtime_error(error);
    }
    Check(engine.IsPlaying() && engine.IsAnimationDemoUsingScript(), "Lua did not start in Simulate in Editor");

    // Project known ground coordinates, then exercise the engine -> Lua click ray in reverse.
    constexpr float aspectRatio = 1.6f;
    const auto project = [&](const glm::vec3& point)
    {
        using namespace DirectX;
        const auto rotation = XMMatrixRotationRollPitchYaw(view.rotation.x, view.rotation.y, view.rotation.z);
        const auto offset = point - view.position;
        const auto local = XMVector3TransformNormal(XMVectorSet(offset.x, offset.y, offset.z, 0), XMMatrixTranspose(rotation));
        const float tangent = std::tan(fov * 0.5f);
        const float depth = XMVectorGetZ(local) * tangent;
        return ViewportClick{{0.5f + XMVectorGetX(local) / (2 * depth * aspectRatio),
            0.5f - XMVectorGetY(local) / (2 * depth)}, aspectRatio};
    };

    GameTimer timer;
    timer.Reset();
    FrameContext frame{timer, {}, 0.0f};
    const auto update = [&]
    {
        Sleep(2);
        timer.Tick();
        const auto previous = registry.get<TransformComponent>(zak).position;
        engine.Update(frame);
        engine.GetAnimation().Update(registry, timer.DeltaTime(), engine.IsPlaying());
        frame.click.reset();
        const auto& transform = registry.get<TransformComponent>(zak);
        const auto offset = transform.position - previous;
        if (glm::length(offset) > 0.00001f)
        {
            const glm::vec3 forward{-std::sin(transform.rotation.y), 0.0f, -std::cos(transform.rotation.y)};
            Check(glm::dot(glm::normalize(offset), forward) > 0.999f, "Zak moved sideways or backwards");
            Check(std::abs(transform.position.y - initial.position.y) < 1e-5f, "Click altered the rig height");
        }
        const auto scriptError = engine.GetScripts().GetError(zak);
        Check(scriptError.empty(), scriptError.c_str());
    };

    update();
    frame.input.keys['W'] = true;
    frame.input.keys['D'] = true;
    update();
    frame.input = {};
    Check(registry.get<TransformComponent>(zak).position == initial.position, "WASD still moves Zak");
    frame.click = ViewportClick{{0.5f, 0.0f}, aspectRatio};
    update();
    const auto outside = field.position + glm::vec3(0, 0, field.scale.z * 0.5f + 0.8f);
    frame.click = project(outside);
    update();
    Check(registry.get<TransformComponent>(zak).position == initial.position, "Sky or outside-board click moved Zak");

    const glm::vec3 first(initial.position.x + 0.45f, field.position.y, initial.position.z);
    frame.click = project(first);
    update();
    Check(animation.CurrentState() == "Locomotion" && animation.graph.blendInput.y == 0.0f,
        "Ground click did not drive forward-only locomotion");
    Check(animation.graph.weights.front().name == "Walk" && animation.graph.weights.front().weight > 0.999f,
        "Lua did not select the forward walk point");
    const glm::vec3 second(initial.position.x - 0.16f, field.position.y, initial.position.z + 0.16f);
    frame.click = project(second);
    for (int step = 0; step < 160; ++step)
    {
        update();
        if (animation.CurrentState() == "Idle")
        {
            break;
        }
    }
    const auto destination = glm::vec3(second.x, initial.position.y, second.z);
    Check(glm::length(registry.get<TransformComponent>(zak).position - destination) < 0.002f &&
        animation.CurrentState() == "Idle", "Zak did not stop at the most recent in-bounds point");
    Check(registry.get<TransformComponent>(otherZak).position == otherPosition &&
        registry.get<TransformComponent>(camera).position == view.position &&
        registry.get<TransformComponent>(camera).rotation == view.rotation, "Moving Zak changed the other actor or camera");
    if (!engine.SetAnimationDemoSimulation(false, error))
    {
        throw std::runtime_error(error);
    }
    Check(!engine.IsPlaying() && registry.get<TransformComponent>(zak).position == initial.position,
        "Stopping simulation did not restore the editor scene");
    CheckDebugLayer(renderer);
    std::cout << "ZAK_CLICK_TO_MOVE_PASS Lua simulation, invalid clicks, retarget, forward pose, arrival and reset" << std::endl;
    PostQuitMessage(0);
}

void EditorValidation::CheckZakAnimationAcceptance(Engine& engine, D3DRenderAdapter& renderer)
{
    auto& editor = *Editor_GetContext();
    editor.showAnimationGraph = true;
    auto& registry = engine.GetRegistry();
    auto& system = engine.GetAnimation();
    const auto zak = Find(registry, "Zak - Player");
    auto& player = registry.get<AnimationComponent>(zak);
    auto& mesh = registry.get<MeshComponent>(zak);
    if (!player.graph.asset || player.palette.empty())
    {
        return;
    }

    std::string error;
    if (stage == 1)
    {
        PostQuitMessage(0);
        stage = 10;
        return;
    }
    if (stage == 2)
    {
        Check(player.CurrentState() == "Idle" && player.graph.phase == 0.0 && player.settings.speed == 1.0f &&
            !player.GraphPreview() && player.diagnostic.empty() && !engine.IsPlaying(),
            "Scene reload did not recreate the authored animation instance");
        if (!engine.SetAnimationDemoSimulation(true, error))
        {
            throw std::runtime_error(error);
        }
        Editor_SelectEntity(editor, zak);
        frames = 0;
        stage = 3;
        return;
    }
    if (stage == 3)
    {
        const auto statistics = system.GetStatistics();
        if (statistics.active != 2)
        {
            return;
        }
        Check(std::isfinite(statistics.milliseconds) && statistics.milliseconds > 0.0 &&
            player.CurrentState() == "Idle" && player.diagnostic.empty(), "Live counters or restarted animation are invalid");
        animationCpuTotal += statistics.milliseconds;
        if (++frames >= 30)
        {
            CheckDebugLayer(renderer);
            std::cout << "ZAK_ANIMATION_ACCEPTANCE_PASS active=" << statistics.active
                << " mean_cpu_ms=" << animationCpuTotal / frames << " frames=" << frames
                << " artifacts=" << AssetPaths::ToUtf8(output) << std::endl;
            stage = 1;
        }
        return;
    }
    if (stage == 40)
    {
        if (++frames >= 3)
        {
            graphCaptureFilename = "missing-clip.bmp";
            stage = 41;
        }
        return;
    }
    if (stage == 41)
    {
        if (!engine.LoadScene(engine.GetScenePath(), error))
        {
            throw std::runtime_error(error);
        }
        stage = 2;
        return;
    }

    Check(engine.IsAnimationDemoUsingScript(), "Expected the click-to-move Zak scene");
    Editor_SelectEntity(editor, zak);
    editor.showStatistics = true;
    if (!engine.SetAnimationDemoSimulation(true, error))
    {
        throw std::runtime_error(error);
    }
    engine.GetAnimationDemo().overrideParameters = true;
    system.Update(registry, 0.0f, true);
    Check(player.SetFloat("Forward", 1.05f) && player.SetBool("Moving", true), "Cannot change runtime parameters");
    system.Update(registry, 0.0f, true);
    Check(player.CurrentState() == "Locomotion" && player.graph.duration > 0.0f, "Changing Moving did not enter locomotion");

    player.settings.speed = 0.5f;
    system.Update(registry, 0.1f, true);
    const double slowAdvance = player.graph.phase;
    player.settings.speed = 2.0f;
    system.Update(registry, 0.1f, true);
    const double fastAdvance = player.graph.phase - slowAdvance;
    Check(slowAdvance > 0.0 && std::abs(fastAdvance / slowAdvance - 4.0) < 0.01,
        "Playback speed did not change normalized time correctly");
    Check(player.Trigger("Attack"), "Cannot issue the action trigger");
    system.Update(registry, 0.0f, true);
    system.Update(registry, 0.025f, true);
    const auto& blend = player.graph;
    Check(player.CurrentState() == "Dagger Attack" && blend.phase > 0.0 && blend.phase < 1.0 &&
        blend.elapsed > 0.0f && blend.elapsed < blend.duration &&
        !blend.sourceWeights.empty() && blend.sourceWeights.front().name == "Walk" &&
        !blend.weights.empty() && blend.weights.front().name == "Dagger Attack",
        "Action transition did not expose both live clip contributions");
    for (int step = 0; step < 60 && player.CurrentState() != "Locomotion"; ++step)
    {
        system.Update(registry, 0.05f, true);
    }
    Check(player.CurrentState() == "Locomotion", "Action did not return to the previous locomotion");
    Check(player.SetBool("Moving", false), "Cannot clear Moving");
    system.Update(registry, 0.05f, true);
    Check(player.CurrentState() == "Idle", "Changing Moving did not return to Idle");

    const auto rig = mesh.meshID;
    mesh.meshID = registry.get<MeshComponent>(Find(registry, "Ground")).meshID;
    system.Update(registry, 0.0f, true);
    Check(player.diagnostic.find("mesh contains no skin") != std::string::npos, "Unskinned mesh did not report incompatibility");
    mesh.meshID = rig;
    system.Update(registry, 0.0f, true);
    const auto authored = *player.graph.asset;
    auto invalidBone = authored;
    invalidBone.requiredBones.emplace_back("__diagnostic_missing_bone__");
    player.SetGraphPreview(std::move(invalidBone));
    system.Update(registry, 0.0f, true);
    Check(player.diagnostic.find("required bone '__diagnostic_missing_bone__' is missing") != std::string::npos &&
        !player.palette.empty(), "Unknown bone did not report incompatibility with a bind pose fallback");

    auto invalidClip = authored;
    auto initial = std::find_if(invalidClip.states.begin(), invalidClip.states.end(),
        [&](const AnimationState& state) { return state.id == invalidClip.initial; });
    initial->clip = "__diagnostic_missing_clip__";
    player.SetGraphPreview(std::move(invalidClip));
    system.Update(registry, 0.0f, true);
    Check(player.diagnostic.find("State 'Idle': clip '__diagnostic_missing_clip__' is missing") != std::string::npos &&
        !player.palette.empty(), "Missing clip did not report its state or keep a renderable pose");
    Check(system.LoadGraph(player.settings.graph)->FindState(authored.initial)->clip == "Idle",
        "The diagnostic preview modified the shared graph");

    output = std::filesystem::temp_directory_path() / ("LSZakAnimationAcceptance-" + std::to_string(GetCurrentProcessId()));
    std::filesystem::create_directories(output);
    frames = 0;
    stage = 40;
}

void EditorValidation::CheckAnimationGraph(Engine& engine, D3DRenderAdapter& renderer)
{
    auto& registry = engine.GetRegistry();
    auto& animation = engine.GetAnimation();
    auto& demo = engine.GetAnimationDemo();
    auto& editor = *Editor_GetContext();
    const auto controlled = Find(registry, "Zak - Player");
    const auto second = Find(registry, "Zak - Walk");
    auto& player = registry.get<AnimationComponent>(controlled);
    auto& independent = registry.get<AnimationComponent>(second);
    const auto meshID = registry.get<MeshComponent>(controlled).meshID;
    const auto& mesh = engine.GetResources().GetMesh(meshID);
    Check(mesh.state != ResourceState::Failed, mesh.error.c_str());
    if (mesh.state != ResourceState::Ready || !player.graph.asset || player.palette.empty())
    {
        return;
    }
    if (stage == 2)
    {
        Check(player.CurrentState() == "Idle" && player.time == 0.0, "Reopened graph did not initialize to Idle");
        Check(player.diagnostic.empty() && player.settings.graph == graphReference,
            "Reopened scene lost the corrected graph assignment");
        demo.simulate = true;
        demo.overrideParameters = true;
        editor.showAnimationGraph = true;
        editor.showStatistics = true;
        Editor_SelectEntity(editor, controlled);
        frames = 0;
        stage = 30;
        return;
    }
    if (stage >= 30 && stage < 34)
    {
        const char* const files[] = {"walk-forward.bmp", "walk-backward.bmp", "walk-left.bmp", "walk-right.bmp"};
        const glm::vec2 axes[] = {{1.05f, 0}, {-1.05f, 0}, {0, -1.05f}, {0, 1.05f}};
        const int index = stage - 30;
        if (frames == 0)
        {
            player.Play();
            player.SetFloat("Forward", axes[index].x);
            player.SetFloat("Lateral", axes[index].y);
            player.SetBool("Moving", true);
            animation.Update(registry, 0.3f, true);
            animation.Update(registry, 0.3f, true);
            player.graph.phase = 0.32;
            player.Pause();
            player.dirty = true;
            animation.Update(registry, 0, true);
        }
        if (++frames == 3)
        {
            graphCaptureFilename = files[index];
            frames = 0;
            ++stage;
        }
        return;
    }
    if (stage == 34)
    {
        player.Play();
        demo.overrideParameters = false;
        demo.orbit = true;
        frames = 0;
        stage = 3;
        return;
    }
    if (stage == 3)
    {
        if (player.CurrentState() != "Locomotion" || ++frames < 25)
        {
            return;
        }
        Check(animation.GetStatistics().active == 2, "Incorrect live animation instance count");
        Check(renderer.mGeometries.contains(meshID), "Animated mesh did not reach renderer");
        CheckDebugLayer(renderer);
        std::cout << "ANIMATION_GRAPH_PASS active=" << animation.GetStatistics().active
            << " animation_ms=" << animation.GetStatistics().milliseconds << " capture="
            << AssetPaths::ToUtf8(output / "editor.bmp") << std::endl;
        stage = 1;
        return;
    }
    if (stage == 1)
    {
        PostQuitMessage(0);
        stage = 10;
        return;
    }

    Check(meshID == registry.get<MeshComponent>(second).meshID, "Zak actors do not share the mesh");
    Check(mesh.animation->clips.size() == 18, "Missing imported lab clips");
    graphReference = player.settings.graph;
    const auto originalGraph = *player.graph.asset;
    const auto originalTransform = registry.get<TransformComponent>(controlled);
    const auto generation = engine.GetSceneGeneration();
    demo.simulate = true;
    animation.Update(registry, 0, true);
    const auto step = [&](InputState input, int count = 1)
    {
        for (int frame = 0; frame < count; ++frame)
        {
            demo.Update(registry, generation, input, 1.0f / 60.0f, false, false);
            animation.Update(registry, 1.0f / 60.0f, true);
            std::fill(std::begin(input.keysPressed), std::end(input.keysPressed), false);
        }
    };
    InputState forward;
    forward.keys['W'] = true;
    InputState back;
    back.keys['S'] = true;
    InputState right;
    right.keys['D'] = true;
    InputState left;
    left.keys['A'] = true;
    InputState diagonal = forward;
    diagonal.keys['D'] = true;
    const auto weight = [&](const char* clip)
    {
        float total = 0.0f;
        for (const auto& entry : player.graph.weights)
        {
            if (entry.name == clip)
            {
                total += entry.weight;
            }
        }
        return total;
    };
    step({});
    Check(player.CurrentState() == "Idle", "Initial state is not Idle");
    step(forward);
    Check(player.CurrentState() == "Locomotion" && player.graph.duration > 0.0f &&
        player.graph.elapsed == 0.0f, "Idle -> Locomotion did not start a cross-fade");
    const auto atInterruption = player.palette;
    InputState attack = forward;
    attack.keysPressed[VK_SPACE] = true;
    attack.keys[VK_SPACE] = true;
    step(attack);
    Check(player.CurrentState() == "Dagger Attack" && player.graph.interrupted, "Attack did not interrupt the fade");
    for (size_t index = 0; index < atInterruption.size(); ++index)
    {
        Check(atInterruption[index].transform == player.palette[index].transform, "Interrupted fade jumped");
    }
    attack.keysPressed[VK_SPACE] = false;
    step(attack, 75);
    Check(player.CurrentState() == "Locomotion", "Held attack repeated or return ignored current movement");
    step(forward, 20);
    Check(player.graph.duration == 0.0f && weight("Walk") > 0.999f, "Forward blend or fade completion failed");
    const auto forwardPose = player.palette;
    step(back, 60);
    Check(weight("Walk Backward") > 0.999f, "Backward input did not select the backward animation");
    const auto backPose = player.palette;
    step(right, 60);
    Check(weight("Walk Right") > 0.999f, "Lateral input did not select the right animation");
    const auto rightPose = player.palette;
    step(left, 60);
    Check(weight("Walk Left") > 0.999f, "Lateral input did not select the left animation");
    const auto differentPose = [](const auto& first, const auto& second)
    {
        for (size_t index = 0; index < first.size(); ++index)
        {
            if (first[index].transform != second[index].transform)
            {
                return true;
            }
        }
        return false;
    };
    Check(differentPose(forwardPose, backPose) && differentPose(forwardPose, rightPose) &&
        differentPose(rightPose, player.palette), "Directional samples produced the same pose");
    step(diagonal);
    float sum = 0.0f;
    for (const auto& entry : player.graph.weights)
    {
        sum += entry.weight;
    }
    Check(weight("Walk") > 0.25f && weight("Walk Right") > 0.25f && std::abs(sum - 1.0f) < 1e-5f,
        "Diagonal did not blend both axes with normalized weights");

    InputState running = forward;
    running.keys[VK_SHIFT] = true;
    step(running);
    Check(player.CurrentState() == "Run", "Run input did not change state");
    InputState crouch;
    crouch.keysPressed['2'] = true;
    step(crouch);
    Check(player.CurrentState() == "Crouch Idle", "Crouch idle did not activate");
    step(forward);
    Check(player.CurrentState() == "Crouch Walk", "Crouch walk did not activate");
    InputState crawl = forward;
    crawl.keysPressed['3'] = true;
    step(crawl);
    Check(player.CurrentState() == "Crawl", "Crawl did not activate");
    step({});
    Check(player.CurrentState() == "Crawl Idle", "Crawl idle did not activate");
    InputState stand = forward;
    stand.keysPressed['1'] = true;
    step(stand);
    Check(player.CurrentState() == "Locomotion", "Standing did not restore locomotion");
    attack.keysPressed[VK_SPACE] = true;
    step(attack);
    step({}, 78);
    Check(player.CurrentState() == "Idle", "Attack completion did not read released input");

    independent.Pause();
    const auto independentPose = independent.palette;
    const double independentTime = independent.time;
    player.settings.speed = 0.5f;
    player.SetFloat("Forward", 1.05f);
    player.SetBool("Moving", true);
    animation.Update(registry, 1.0f / 60.0f, true);
    Check(player.CurrentState() == "Locomotion", "Manual parameters did not drive the graph");
    const double slowStart = player.graph.phase;
    animation.Update(registry, 0.1f, true);
    const double slowDelta = player.graph.phase - slowStart;
    player.settings.speed = 2.0f;
    animation.Update(registry, 0.1f, true);
    Check(player.graph.phase - slowStart > slowDelta * 4.9, "Instance speed did not change the clock");
    Check(independent.time == independentTime && !differentPose(independentPose, independent.palette),
        "The second instance changed when editing the first");
    independent.settings.graph = graphReference;
    animation.Update(registry, 0, true);
    Check(independent.graph.asset == player.graph.asset && independent.CurrentState() == "Idle",
        "Two graph instances did not share the resource or start independently");
    independent.Play();
    independent.SetInt("Stance", 1);
    animation.Update(registry, 0.1f, true);
    Check(independent.CurrentState() == "Crouch Idle" && player.CurrentState() == "Locomotion",
        "A graph parameter changed both instances");
    independent.settings.graph.clear();
    independent.Stop();

    demo.orbit = true;
    const auto beforeOrbit = registry.get<TransformComponent>(controlled).position;
    step({}, 15);
    const auto firstInput = player.graph.blendInput;
    step({}, 25);
    Check(glm::length(beforeOrbit - registry.get<TransformComponent>(controlled).position) > 0.2f &&
        glm::length(firstInput - player.graph.blendInput) > 0.04f, "Orbit did not change actual movement and blend coordinates");
    demo.StopSimulation(registry, generation);
    registry.get<TransformComponent>(controlled) = originalTransform;
    player.settings.speed = 1.0f;

    output = std::filesystem::temp_directory_path() / ("LSAnimationGraph-" + std::to_string(GetCurrentProcessId()));
    std::filesystem::create_directories(output);
    const auto savedScene = output / "roundtrip.json";
    std::string error;
    if (!engine.SaveScene(AssetPaths::ToUtf8(savedScene), error))
    {
        throw std::runtime_error(error);
    }
    auto graph = originalGraph;
    graph.states.front().clip = "__missing_lab_clip__";
    const std::string trial = "Temp/AnimationGraphValidation-" + std::to_string(GetCurrentProcessId()) + ".lsres";
    animation.SaveGraph(trial, graph);
    player.settings.graph = trial;
    animation.Update(registry, 0, false);
    Check(player.diagnostic.find("__missing_lab_clip__") != std::string::npos && !player.palette.empty(),
        "Missing clip did not diagnose and produce a fallback pose");
    Check(player.graph.asset && player.graph.asset->initial == originalGraph.initial, "Invalid clip changed graph topology");
    graph = originalGraph;
    graph.requiredBones.push_back("__missing_lab_bone__");
    animation.SaveGraph(trial, graph);
    animation.Update(registry, 0, false);
    Check(player.diagnostic.find("__missing_lab_bone__") != std::string::npos, "Incompatible skeleton was not detected");
    graph = originalGraph;
    for (auto& edge : graph.transitions)
    {
        if (edge.to == 2)
        {
            edge.duration = 0.0f;
        }
    }
    animation.SaveGraph(trial, graph);
    animation.Update(registry, 0, false);
    Check(player.diagnostic.empty(), "Diagnostic remained after asset repair");
    player.Play();
    player.SetBool("Moving", true);
    animation.Update(registry, 1.0f / 60.0f, false);
    Check(player.CurrentState() == "Locomotion" && player.graph.duration == 0.0f, "Zero-second transition did not cut cleanly");
    std::filesystem::remove(engine.GetResources().ResolveAssetPath(trial));
    if (!engine.LoadScene(AssetPaths::ToUtf8(savedScene), error))
    {
        throw std::runtime_error(error);
    }
    stage = 2;
}

void EditorValidation::CheckAnimation(Engine& engine, D3DRenderAdapter& renderer)
{
    auto& registry = engine.GetRegistry();
    auto& editor = *Editor_GetContext();
    const auto idleEntity = Find(registry, "Zak - Idle");
    const auto walkEntity = Find(registry, "Zak - Walk");
    auto& idle = registry.get<AnimationComponent>(idleEntity);
    auto& walk = registry.get<AnimationComponent>(walkEntity);
    const auto meshID = registry.get<MeshComponent>(idleEntity).meshID;
    Check(meshID == registry.get<MeshComponent>(walkEntity).meshID, "Animation instances did not share the mesh asset");
    const auto& mesh = engine.GetResources().GetMesh(meshID);
    Check(mesh.state != ResourceState::Failed, mesh.error.c_str());
    if (mesh.state != ResourceState::Ready || idle.palette.empty() || walk.palette.empty())
    {
        return;
    }

    const auto textureID = engine.GetResources().GetMaterial(mesh.submeshes.front().material).parameters.albedo;
    Check(textureID != 0, "GLB did not retain the Base Color material");
    const auto& texture = engine.GetResources().GetTexture(textureID);
    Check(texture.state != ResourceState::Failed, texture.error.c_str());
    if (texture.state != ResourceState::Ready)
    {
        return;
    }
    const auto& skeleton = *mesh.animation;
    const auto differs = [](const AnimationComponent& left, const AnimationComponent& right)
    {
        for (size_t index = 0; index < left.palette.size(); ++index)
        {
            if (left.palette[index].transform != right.palette[index].transform)
            {
                return true;
            }
        }
        return false;
    };
    if (engine.IsStandalone())
    {
        if (idle.time <= 0.0 || walk.time <= 0.0)
        {
            return;
        }
        Check(engine.IsPlaying() && differs(idle, walk), "Standalone did not animate the two instances");
        Check(renderer.mGeometries.contains(meshID), "Standalone skinning did not upload the mesh");
        CheckDebugLayer(renderer);
        std::cout << "SKELETAL_STANDALONE_PASS" << std::endl;
        PostQuitMessage(0);
        return;
    }
    switch (stage)
    {
    case 0:
    {
        Check(!engine.IsPlaying() && idle.time == 0.0 && walk.time == 0.0, "Edit scene did not begin at clip start");
        Check(idle.settings.clip == "Idle" && walk.settings.clip == "Walk", "Clip selection did not load");
        Check(skeleton.FindClip("Run") && skeleton.FindClip("Dagger Attack"), "Named clips were lost in import");
        Check(mesh.submeshes.size() == 16 && mesh.GetVertices().front().JointWeights.x > 0.99f,
            "GLB did not retain the weighted character parts");
        Check(differs(idle, walk), "Two clips sampled the same pose");
        Check(renderer.mGeometries.contains(meshID), "Animated mesh did not draw");
        wchar_t fixturePath[4096]{};
        if (GetEnvironmentVariableW(L"LSENGINE_TEST_TRANSFORMED_SKIN", fixturePath, 4096))
        {
            const auto fixtureID = engine.GetResources().LoadMesh(AssetPaths::ToUtf8(fixturePath), true, true);
            const auto& fixture = engine.GetResources().GetMesh(fixtureID);
            Check(fixture.state != ResourceState::Failed, fixture.error.c_str());
            if (!fixture.animation)
            {
                return;
            }
            Check(fixture.submeshes.size() == 2, "Fixture lost a skinned part");
            const auto& rig = *fixture.animation;
            std::vector<glm::mat4> globals;
            std::vector<SkinMatrix> animated;
            rig.Evaluate(rig.FindClip("Move"), 1.0, globals, animated);
            unsigned compared = 0;
            for (const auto& vertex : fixture.GetVertices())
            {
                const auto joint = vertex.JointIndices.x;
                const auto position = glm::vec4(vertex.Position, 1.0f);
                const auto bind = rig.bindPalette[joint].transform * position;
                const auto atEnd = animated[joint].transform * position;
                const auto offset = position.x < 0.0f ? glm::vec3(1.5f, 0.0f, 0.0f) : glm::vec3(0.0f);
                Check(glm::length(glm::vec3(bind - position)) < 0.0001f &&
                    glm::length(glm::vec3(atEnd - position) - offset) < 0.0001f,
                    "Part transform or intermediate node produced an incorrect skin matrix");
                ++compared;
            }
            Check(compared == 6, "Fixture geometry was not checked");
            std::cout << "SKELETAL_TRANSFORMED_PARTS_PASS" << std::endl;
        }
        entt::registry testRegistry;
        const auto instance = testRegistry.create();
        testRegistry.emplace<MeshComponent>(instance).meshID = meshID;
        auto& looping = testRegistry.emplace<AnimationComponent>(instance);
        looping.settings.clip = "Walk";
        looping.Play();
        AnimationSystem testSystem(engine.GetResources(), engine.GetJobs());
        testSystem.Update(testRegistry, 0.0f, false);
        const auto duration = skeleton.FindClip("Walk")->duration;
        testSystem.Update(testRegistry, static_cast<float>(duration * 7.0 + 0.25), false);
        Check(std::abs(looping.time - 0.25) < 0.0001, "Large delta did not wrap the clip");
        const auto folder = std::filesystem::temp_directory_path() / ("LSAnimationPrefab-" + std::to_string(GetCurrentProcessId()));
        std::filesystem::create_directories(folder);
        const auto prefab = folder / "Zak.json";
        SceneSerializer::SavePrefab(registry, walkEntity, prefab, engine.GetAssetRoot());
        const auto saved = SceneSerializer::ReadPrefab(prefab, "Zak");
        Check(saved.animation && saved.animation->clip == "Walk" && saved.animation->loop &&
            saved.animation->playOnStart && saved.animation->speed == 1.0f, "Prefab lost its animation settings");
        Editor_SelectEntity(editor, walkEntity);
        walk.SelectClip("Run");
        walk.Pause();
        walk.Seek(0.35);
        stage = 21;
        break;
    }
    case 21:
        Check(walk.time == 0.35 && idle.time == 0.0 && differs(idle, walk), "Scrubbing changed the other instance");
        walk.Play();
        stage = 22;
        break;
    case 22:
        if (walk.time == 0.35)
        {
            return;
        }
        walk.Stop();
        stage = 23;
        break;
    case 23:
        Check(walk.time == 0.0 && walk.playback == AnimationPlayback::Stopped, "Stop did not seek to zero");
        walk.SelectClip("Dagger Attack");
        walk.settings.loop = false;
        walk.settings.speed = 16.0f;
        stage = 24;
        break;
    case 24:
        if (walk.playback != AnimationPlayback::Finished)
        {
            return;
        }
        Check(walk.time == skeleton.FindClip("Dagger Attack")->duration && idle.time == 0.0,
            "One-shot did not hold the final pose");
        stage = 25;
        break;
    case 25:
        Check(walk.time == skeleton.FindClip("Dagger Attack")->duration, "One-shot resumed unexpectedly");
        walk.settings.clip = "Walk";
        walk.settings.loop = true;
        walk.settings.speed = 1.0f;
        EditorSceneIO::BeginPlay(editor);
        Check(engine.IsPlaying(), "Editor Play failed");
        stage = 26;
        break;
    case 26:
        if (idle.time <= 0.0 || walk.time <= 0.0)
        {
            return;
        }
        Check(differs(idle, walk), "Play on Start did not animate independent poses");
        EditorSceneIO::EndPlay(editor);
        Check(!engine.IsPlaying(), "Editor Stop failed");
        stage = 27;
        break;
    case 27:
        Check(idle.settings.clip == "Idle" && walk.settings.clip == "Walk" &&
            idle.time == 0.0 && walk.time == 0.0 && walk.settings.loop,
            "Restored scene did not keep settings and discard playback state");
        idle.Play();
        walk.Play();
        output = std::filesystem::temp_directory_path() / ("LSAnimationCheck-" + std::to_string(GetCurrentProcessId()));
        std::filesystem::create_directories(output);
        stage = 28;
        break;
    case 28:
        if (++frames < 25)
        {
            return;
        }
        CheckDebugLayer(renderer);
        std::cout << "SKELETAL_ANIMATION_PASS clips=" << skeleton.clips.size()
            << " submeshes=" << mesh.submeshes.size()
            << " independent preview, Run, pause/seek, Stop, one-shot, Play on Start and restore; "
            << AssetPaths::ToUtf8(output / "editor.bmp") << std::endl;
        stage = 1; // Capture after the overlay using the existing preview path.
        break;
    case 1:
        PostQuitMessage(0);
        stage = 10;
        break;
    }
}

void EditorValidation::AfterOverlay(D3DRenderAdapter& renderer)
{
    const bool captureRenderStateEditor = renderStateTest && renderer.mEditorScene && stage == 12 && frames >= 3;
    if (renderStateTest && stage != 1 && !captureRenderStateEditor)
    {
        return;
    }
    if (stage == 4 && frames == 0)
    {
        auto& registry = Editor_GetContext()->engine->GetRegistry();
        registry.destroy(Find(registry, "Ближняя сфера"));
    }
    const int captureStage = materialTest ? 31 : (preview ? 1 : 20);
    const bool captureMaterialEditor = materialTest && stage == 39 && frames >= 2 && Editor_GetContext()->materialPreviewMesh;
    const bool captureEditor = captureMaterialEditor || captureRenderStateEditor;
    if ((!renderStateTest && stage != captureStage && !captureMaterialEditor && graphCaptureFilename.empty()) ||
        capture || output.empty() ||
        ((materialTest || renderStateTest) && std::filesystem::is_regular_file(output / (captureEditor ? "material-editor.bmp" : "editor.bmp"))))
    {
        return;
    }
    const auto bindings = renderer.GetImGuiBindings();
    const bool captureScene = renderStateTest && !captureRenderStateEditor;
    ID3D12Resource* sourceResource = captureScene && renderer.mEditorScene
        ? renderer.mEditorTarget->color.Get() : renderer.CurrentBackBuffer();
    const auto sourceState = captureScene && renderer.mEditorScene
        ? D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE : D3D12_RESOURCE_STATE_RENDER_TARGET;
    const auto description = sourceResource->GetDesc();
    UINT64 bytes = 0;
    bindings.Device->GetCopyableFootprints(&description, 0, 1, 0, &footprint, nullptr, nullptr, &bytes);
    const auto heap = CD3DX12_HEAP_PROPERTIES(D3D12_HEAP_TYPE_READBACK);
    const auto buffer = CD3DX12_RESOURCE_DESC::Buffer(bytes);
    ThrowIfFailed(bindings.Device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &buffer,
        D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&capture)));
    auto barrier = CD3DX12_RESOURCE_BARRIER::Transition(sourceResource, sourceState, D3D12_RESOURCE_STATE_COPY_SOURCE);
    bindings.CommandList->ResourceBarrier(1, &barrier);
    CD3DX12_TEXTURE_COPY_LOCATION source(sourceResource, 0);
    CD3DX12_TEXTURE_COPY_LOCATION destination(capture.Get(), footprint);
    bindings.CommandList->CopyTextureRegion(&destination, 0, 0, 0, &source, nullptr);
    barrier = CD3DX12_RESOURCE_BARRIER::Transition(sourceResource, D3D12_RESOURCE_STATE_COPY_SOURCE, sourceState);
    bindings.CommandList->ResourceBarrier(1, &barrier);
}

void EditorValidation::CaptureCompleted(D3DRenderAdapter& renderer)
{
    if (!capture)
    {
        return;
    }
    // Only the opt-in validation capture waits. Runtime picking never does.
    renderer.FlushCommandQueue();
    void* data = nullptr;
    ThrowIfFailed(capture->Map(0, nullptr, &data));
    const uint32_t width = footprint.Footprint.Width;
    const uint32_t height = footprint.Footprint.Height;
    BITMAPFILEHEADER fileHeader = {};
    fileHeader.bfType = 0x4d42;
    fileHeader.bfOffBits = sizeof(BITMAPFILEHEADER) + sizeof(BITMAPINFOHEADER);
    fileHeader.bfSize = fileHeader.bfOffBits + width * height * 4;
    BITMAPINFOHEADER imageHeader = {};
    imageHeader.biSize = sizeof(imageHeader);
    imageHeader.biWidth = width;
    imageHeader.biHeight = -LONG(height);
    imageHeader.biPlanes = 1;
    imageHeader.biBitCount = 32;
    const auto filename = graphCaptureFilename.empty() ?
        ((materialTest && stage == 39) || (renderStateTest && stage == 12) ? "material-editor.bmp" : "editor.bmp") :
        std::exchange(graphCaptureFilename, {});
    std::ofstream file(output / filename, std::ios::binary);
    file.write(reinterpret_cast<const char*>(&fileHeader), sizeof(fileHeader));
    file.write(reinterpret_cast<const char*>(&imageHeader), sizeof(imageHeader));
    std::vector<uint8_t> row(width * 4);
    for (uint32_t y = 0; y < height; ++y)
    {
        std::memcpy(row.data(), static_cast<uint8_t*>(data) + footprint.Offset + y * footprint.Footprint.RowPitch, row.size());
        for (uint32_t x = 0; x < width; ++x)
        {
            std::swap(row[x * 4], row[x * 4 + 2]);
        }
        file.write(reinterpret_cast<const char*>(row.data()), row.size());
    }
    file.close();
    if (renderStateTest && stage == 1)
    {
        CheckRenderStatePixels(static_cast<const uint8_t*>(data) + footprint.Offset,
            footprint.Footprint.RowPitch, width, height);
    }
    capture->Unmap(0, nullptr);
    capture.Reset();
}


void EditorValidation::CheckMaterials(Engine& engine, D3DRenderAdapter& renderer)
{
    auto& registry = engine.GetRegistry();
    auto& resources = engine.GetResources();
    auto& context = *Editor_GetContext();
    const auto meshFor = [&](const char* name)
    {
        return registry.get<MeshComponent>(Find(registry, name)).meshID;
    };
    const auto materialFor = [&](const char* name) -> Material&
    {
        const auto& mesh = resources.GetMesh(meshFor(name));
        Check(!mesh.submeshes.empty(), "Material demo mesh did not load");
        return resources.GetMaterial(mesh.submeshes.front().material);
    };
    const auto pick = [&](const glm::vec3& position)
    {
        const float distance = position.z + 14;
        const float tangent = std::tan(1.05f * 0.5f);
        const float aspect = float(context.viewport.width) / context.viewport.height;
        Pick(context, 0.5f + position.x / (2 * distance * tangent * aspect),
            0.5f - (position.y - 2) / (2 * distance * tangent));
    };
    const auto stats = renderer.GetSurfaceCacheStats();

    switch (stage)
    {
    case 0:
    {
        if (++frames < 90)
        {
            return;
        }
        Check(stats.created == 4, "Expected two default PSOs and one each for masked and Unlit");
        output = std::filesystem::temp_directory_path() / ("LSMaterialCheck-" + std::to_string(GetCurrentProcessId()));
        std::filesystem::create_directories(output);
        stage = 31;
        if (!engine.IsStandalone())
        {
            Check(context.viewport.visible, "Material editor viewport is hidden");
            pick(glm::vec3(0, 2, 0));
        }
        break;
    }
    case 31:
    {
        if (engine.IsStandalone())
        {
            CheckDebugLayer(renderer);
            std::cout << "MATERIAL_STANDALONE_PASS " << AssetPaths::ToUtf8(output / "editor.bmp") << std::endl;
            PostQuitMessage(0);
            stage = 40;
            return;
        }
        if (context.viewport.pendingPick)
        {
            return;
        }
        if (context.selected != Find(registry, "Behind grille"))
        {
            const auto* selected = registry.try_get<TagComponent>(context.selected);
            std::cerr << "Mask hole selected " << (selected ? selected->tag : "nothing") << std::endl;
            Check(false, "Mask hole blocked the entity behind the grille");
        }
        // The grid bars are at texels 3..6 of each 16 texel tile.
        pick(glm::vec3(4.8f * (36.5f / 64 - 0.5f), 2, 0));
        stage = 32;
        break;
    }
    case 32:
    {
        if (context.viewport.pendingPick)
        {
            return;
        }
        Check(context.selected == Find(registry, "Masked grille"), "Opaque mask pixel did not select the grille");
        Material& material = materialFor("Rough dielectric");
        material.parameters.roughness = 0.31f;
        material.parameters.normal = materialFor("ORM and normal").parameters.normal;
        material.parameters.albedo = materialFor("Masked grille").parameters.albedo;
        materialStats = stats;
        stage = 33;
        break;
    }
    case 33:
    {
        Check(stats.created == materialStats.created && stats.misses == materialStats.misses &&
            stats.hits > materialStats.hits, "Texture/constant edit missed the existing PSO cache");
        auto base = std::make_shared<MaterialBase>();
        base->mode = SurfaceMode::Masked;
        materialFor("Rough dielectric").base = base;
        materialStats = stats;
        stage = 34;
        break;
    }
    case 34:
    {
        Check(stats.created == materialStats.created + 1, "New masked state should create exactly one PSO");
        const auto shaderPath = output / "ReloadProbe.hlsl";
        const auto sourceDirectory = std::filesystem::absolute("Shaders");
        for (const char* include : {"Surface.hlsli", "SurfaceOutput.hlsli", "LightingUtil.hlsl"})
        {
            std::filesystem::copy_file(sourceDirectory / include, output / include,
                std::filesystem::copy_options::overwrite_existing);
        }
        std::filesystem::copy_file(sourceDirectory / "Unlit.hlsl", shaderPath,
            std::filesystem::copy_options::overwrite_existing);
        auto base = std::make_shared<MaterialBase>();
        base->program.file = shaderPath.wstring();
        materialFor("Rough dielectric").base = base;
        materialStats = stats;
        stage = 35;
        break;
    }
    case 35:
    {
        Check(stats.created == materialStats.created + 1, "A different shader program should create exactly one PSO");
        std::ofstream(output / "ReloadProbe.hlsl") << "not a valid HLSL program\n";
        Check(!renderer.ReloadShaders(), "Broken HLSL was accepted by reload");
        Check(renderer.GetSurfaceDiagnostic().find("ReloadProbe.hlsl") != std::string::npos,
            "Reload diagnostic did not identify the broken program");
        materialStats = renderer.GetSurfaceCacheStats();
        stage = 36;
        break;
    }
    case 36:
    {
        Check(stats.created == materialStats.created && stats.hits > materialStats.hits,
            "Failed reload did not keep the working pipeline");
        MaterialDesc broken;
        broken.name = "Missing map and shader";
        broken.albedoTexture = (output / "MissingMap.png").wstring();
        broken.surface.emplace().program.file = (output / "MissingShader.hlsl").wstring();
        resources.SetMeshMaterial(meshFor("Rough dielectric"), resources.CreateTexturedMaterial(broken));
        stage = 37;
        frames = 0;
        break;
    }
    case 37:
    {
        if (++frames < 60)
        {
            return;
        }
        const auto& parameters = materialFor("Rough dielectric").parameters;
        Check(resources.GetTexture(parameters.albedo).state == ResourceState::Failed,
            "A missing explicit map must retain Failed state");
        const auto materialId = resources.GetMesh(meshFor("Rough dielectric")).submeshes.front().material;
        const auto& gpu = *renderer.GetOrLoadMaterial(materialId);
        Check(gpu.DiffuseSrvHeapIndex == renderer.mTextures.at(std::to_string(resources.GetPlaceholderTexture()))->alternateSrvIndex,
            "Missing color map did not bind the checker in sRGB");
        MaterialDesc description;
        description.name = "Preview material";
        description.color = {0.25f, 0.48f, 0.85f};
        description.roughness = 0.29f;
        description.surface.emplace().defaults.metallic = 0.27f;
        description.surface->defaults.uvOffset = {0.1f, 0.2f};
        description.surface->defaults.baseColor.a = 0.91f;
        const std::string path = AssetPaths::ToUtf8(output / L"Материал.lsmaterial");
        resources.SaveMaterialAsset(path, description);
        const MaterialID asset = resources.LoadMaterialAsset(path);
        Check(resources.LoadMaterialAsset(path) == asset, "Repeated file assignment created another material");
        const auto& restored = resources.GetMaterial(asset).parameters;
        Check(restored.baseColor == glm::vec4(description.color, 0.91f) &&
            restored.metallic == 0.27f && restored.uvOffset == glm::vec2(0.1f, 0.2f),
            "Material file round trip lost parameters");
        description.roughness = 0.35f;
        resources.SaveMaterialAsset(path, description);
        Check(resources.LoadMaterialAsset(path) == asset && resources.GetMaterial(asset).parameters.roughness == 0.35f,
            "Saving an assigned material did not update existing references");

        const auto grille = Find(registry, "Masked grille");
        const MeshID mesh = meshFor("Masked grille");
        const MaterialID original = resources.GetMesh(mesh).submeshes.front().material;
        registry.emplace<MaterialComponent>(grille, MaterialComponent{path, asset, {}});
        const auto snapshot = output / "MaterialComponentScene.json";
        SceneSerializer::Save(engine.GetWorld(), AssetPaths::ToUtf8(snapshot), engine.GetAssetRoot());
        const auto roundTrip = SceneSerializer::Read(AssetPaths::ToUtf8(snapshot));
        bool restoredComponent = false;
        World testWorld;
        for (const auto& entity : roundTrip.entities)
        {
            if (entity.tag == "Masked grille")
            {
                SceneSerializer::CreateEntity(testWorld, resources, entity);
                const auto restoredEntity = Find(testWorld.registry, "Masked grille");
                const auto& component = testWorld.registry.get<MaterialComponent>(restoredEntity);
                restoredComponent = component.assetPath == path && component.material == asset;
                break;
            }
        }
        Check(restoredComponent, "Material component did not survive scene save and load");
        Check(resources.GetMesh(mesh).submeshes.front().material == original,
            "Component assignment altered a shared mesh");

        pick(glm::vec3(0, 2, 0));
        stage = 38;
        break;
    }
    case 38:
    {
        if (context.viewport.pendingPick)
        {
            return;
        }
        const auto grille = Find(registry, "Masked grille");
        Check(context.selected == grille, "Scene draw ignored the entity's opaque material component");
        registry.remove<MaterialComponent>(grille);
        Editor_OpenMaterial(context, AssetPaths::ToUtf8(output / L"Материал.lsmaterial"));
        stage = 39;
        frames = 0;
        pick(glm::vec3(0, 2, 0));
        break;
    }
    case 39:
    {
        if (++frames < 3 || context.viewport.pendingPick || !context.materialPreviewMesh)
        {
            return;
        }
        Check(context.selected == Find(registry, "Behind grille"), "Removing the component did not restore the mask");
        Check(std::filesystem::is_regular_file(output / "material-editor.bmp"), "Material editor preview was not captured");
        CheckDebugLayer(renderer);
        std::cout << "MATERIAL_SMOKE_PASS created=" << stats.created << " hits=" << stats.hits
            << " misses=" << stats.misses << " capture=" << AssetPaths::ToUtf8(output / "editor.bmp") << std::endl;
        std::cout << "MATERIAL_EDITOR_PASS " << AssetPaths::ToUtf8(output / "material-editor.bmp") << std::endl;
        PostQuitMessage(0);
        stage = 40;
        break;
    }
    }
}

void EditorValidation::CheckRenderStatePixels(const uint8_t* pixels, uint32_t rowPitch, uint32_t width, uint32_t height)
{
    const auto sample = [&](const glm::vec3& position)
    {
        const float distance = position.z + 18.0f;
        const float tangent = std::tan(1.05f * 0.5f);
        const float aspect = float(width) / height;
        const int pixelX = std::clamp(int((0.5f + position.x / (2 * distance * tangent * aspect)) * width), 0, int(width) - 1);
        const int pixelY = std::clamp(int((0.5f - position.y / (2 * distance * tangent)) * height), 0, int(height) - 1);
        const auto* color = pixels + pixelY * rowPitch + pixelX * 4;
        return glm::ivec3(color[0], color[1], color[2]);
    };
    const auto orange = sample({-4.75f, 4.65f, -1.5f});
    Check(orange.r > orange.b + 80, "Opaque near orange did not occlude blue");
    const auto cyan = sample({0, -0.4f, 1});
    Check(cyan.g > cyan.r + 80 && cyan.b > cyan.r + 80, "Depth Test Off did not show cyan behind gray");
    const auto writeOn = sample({5.0f, -0.4f, -1});
    const auto writeOff = sample({-5.0f, -5.0f, -1});
    Check(writeOn.r > writeOn.b + 80, "Depth Write On failed to occlude the later far sphere");
    Check(writeOff.b > writeOff.r + 80, "Depth Write Off still occluded the later far sphere");
    const auto greater = sample({0, -5.6f, 0});
    Check(greater.g > greater.r + 80, "Greater depth comparison did not show the occluded green surface");
    const auto unconditional = sample({5.2f, -5.6f, 0});
    Check(unconditional.b > unconditional.r + 80, "Test Off + Write On did not unconditionally replace near depth");
    const auto additive = sample({-5.2f, -0.05f, 0});
    Check(additive.r > 90 && additive.g > 90, "Additive overlap did not accumulate red and green");
    const auto alpha = sample({4.9f, 4.8f, -1});
    // Encoded gray, then straight-alpha red, green, blue at alpha 0.5; allow UNORM rounding.
    Check(std::abs(alpha.r - 83) <= 5 && std::abs(alpha.g - 138) <= 5 && std::abs(alpha.b - 174) <= 5,
        "Alpha layers did not blend back to front over their opaque backdrop");
    const auto foreground = sample({6.1f, 4.0f, -2});
    Check(foreground.r > 200 && foreground.g > 180 && foreground.b < 100,
        "Transparent layers ignored the opaque foreground depth");
    const auto hole = sample({0.3f, 4.5f, -1});
    const auto bar = sample({0, 4.8f, -1});
    Check(hole.b > hole.r + 80 && bar.r > 200 && bar.g > 200 && bar.b > 200,
        "Masked clip did not preserve holes and opaque bars");
    std::cout << "RENDER_STATE_GPU_PIXELS_PASS " << width << "x" << height << std::endl;
}

void EditorValidation::CheckRenderStates(Engine& engine, D3DRenderAdapter& renderer)
{
    auto& resources = engine.GetResources();
    auto& registry = engine.GetRegistry();
    auto& context = *Editor_GetContext();
    const auto pick = [&](const glm::vec3& position, const char* name)
    {
        const float distance = position.z + 18;
        const float tangent = std::tan(1.05f * 0.5f);
        const float aspect = float(context.viewport.width) / context.viewport.height;
        expected = Find(registry, name);
        Pick(context, 0.5f + position.x / (2 * distance * tangent * aspect),
            0.5f - position.y / (2 * distance * tangent));
    };
    if (stage == 0)
    {
        if (++frames < 120 || resources.HasPendingLoads())
        {
            return;
        }
        output = std::filesystem::temp_directory_path() / ("LSRenderStates-" + std::to_string(GetCurrentProcessId()));
        std::filesystem::create_directories(output);
        Check(renderer.GetSurfaceDiagnostic().empty(), "Demo material pipeline failed");
        stage = 1;
        return;
    }
    if (stage == 1)
    {
        Check(std::filesystem::is_regular_file(output / "editor.bmp"), "Render-state scene capture missing");
        if (!engine.IsStandalone())
        {
            pick({-4.75f, 4.65f, -1.5f}, "01 Near orange cube");
            stage = 2;
            return;
        }
        stage = 10;
    }
    if (stage >= 2 && stage <= 6)
    {
        if (context.viewport.pendingPick)
        {
            return;
        }
        Check(context.selected == expected, "Render-state demo picking selected the wrong entity");
        if (stage == 2)
        {
            pick({0.3f, 4.5f, -1}, "02 Blue behind grille");
        }
        else if (stage == 3)
        {
            pick({0, 4.8f, -1}, "02 Masked grille");
        }
        else if (stage == 4)
        {
            pick({4.9f, 4.8f, -1}, "03 AlphaBlue");
        }
        else if (stage == 5)
        {
            pick({6.1f, 4.0f, -2}, "03 Opaque foreground cube");
        }
        else
        {
            std::cout << "RENDER_STATE_PICK_OPAQUE_MASK_ALPHA_PASS" << std::endl;
            stage = 10;
        }
        if (stage < 10)
        {
            ++stage;
        }
        return;
    }
    if (stage == 10)
    {
        const auto entity = Find(registry, "01 Near orange cube");
        renderStateMaterial = registry.get<MaterialComponent>(entity).material;
        originalMaterial = SceneSerializer::ReadMaterialAsset(resources.ResolveAssetPath("Assets/MaterialRenderStatesDemo/Orange.lsmaterial"));
        MaterialDesc probe = originalMaterial;
        probe.roughness = 0.2f;
        probe.albedoTexture = L"Assets/MaterialRenderStatesDemo/Mask.png";
        const auto shaderDirectory = std::filesystem::absolute("Shaders");
        for (const char* include : {"Surface.hlsli", "SurfaceOutput.hlsli", "LightingUtil.hlsl", "Unlit.hlsl"})
        {
            std::filesystem::copy_file(shaderDirectory / include, output / include,
                std::filesystem::copy_options::overwrite_existing);
        }
        probe.surface->program.file = (output / "Unlit.hlsl").wstring();
        resources.UpdateTexturedMaterial(renderStateMaterial, probe);
        const auto append = [&](const MaterialRenderState& state)
        {
            if (std::find(renderStates.begin(), renderStates.end(), state) == renderStates.end())
            {
                renderStates.push_back(state);
            }
        };
        append({});
        MaterialRenderState state;
        state.depthTest = false;
        append(state);
        state.depthWrite = false;
        append(state);
        state = {};
        state.depthWrite = false;
        append(state);
        for (size_t index = 0; index < DepthComparisonNames.size(); ++index)
        {
            state = {};
            state.depthCompare = static_cast<DepthComparison>(index);
            append(state);
        }
        append(MaterialRenderState::AlphaBlend());
        append(MaterialRenderState::Additive());
        for (size_t index = 0; index < BlendFactorNames.size(); ++index)
        {
            state = MaterialRenderState::AlphaBlend();
            state.sourceColor = static_cast<BlendFactor>(index);
            append(state);
            state = MaterialRenderState::AlphaBlend();
            state.destinationColor = static_cast<BlendFactor>(index);
            append(state);
            state = MaterialRenderState::AlphaBlend();
            state.sourceAlpha = static_cast<BlendFactor>(index);
            append(state);
            state = MaterialRenderState::AlphaBlend();
            state.destinationAlpha = static_cast<BlendFactor>(index);
            append(state);
        }
        for (size_t index = 0; index < BlendOperationNames.size(); ++index)
        {
            state = MaterialRenderState::AlphaBlend();
            state.colorOperation = static_cast<BlendOperation>(index);
            append(state);
            state = MaterialRenderState::AlphaBlend();
            state.alphaOperation = static_cast<BlendOperation>(index);
            append(state);
        }
        expectedPipelines = 0;
        renderStateIndex = 0;
        frames = 0;
        stage = 11;
        // The first probe is drawn after this Tick.
        resources.SetMaterialRenderState(renderStateMaterial, renderStates.front());
        ++expectedPipelines;
        return;
    }
    if (stage == 11)
    {
        // The inspector can render unrelated asset thumbnails while the probe is running.
        const auto probePath = (output / "Unlit.hlsl").lexically_normal().generic_wstring();
        const auto probePipelines = std::count_if(renderer.mSurfacePipelines.begin(), renderer.mSurfacePipelines.end(),
            [&](const auto& pipeline) { return pipeline.first.program.file == probePath; });
        Check(probePipelines == expectedPipelines,
            "Changing one state field did not create exactly one probe PSO, or revisiting one created another");
        Check(renderer.GetSurfaceDiagnostic().empty(), "Render-state combination failed D3D12 pipeline validation");
        const auto& state = renderStates[renderStateIndex % renderStates.size()];
        MaterialDesc description = originalMaterial;
        description.surface->renderState = state;
        const auto path = AssetPaths::ToUtf8(output / "RoundTrip.lsmaterial");
        resources.SaveMaterialAsset(path, description);
        const MaterialID asset = resources.LoadMaterialAsset(path);
        Check(SceneSerializer::ReadMaterialAsset(AssetPaths::FromUtf8(path)).surface->renderState == state,
            "Render-state material file round trip lost fields");
        description.roughness = 0.37f;
        resources.SaveMaterialAsset(path, description);
        Check(resources.LoadMaterialAsset(path) == asset && resources.GetMaterial(asset).base->renderState == state &&
            resources.GetMaterial(asset).parameters.roughness == 0.37f, "Live file save did not update the cached material");
        ++renderStateIndex;
        if (renderStateIndex < renderStates.size() * 2)
        {
            resources.SetMaterialRenderState(renderStateMaterial, renderStates[renderStateIndex % renderStates.size()]);
            Check(resources.GetMaterial(renderStateMaterial).parameters.roughness == 0.2f &&
                resources.GetMaterial(renderStateMaterial).parameters.albedo != 0,
                "Render-state API discarded constants or texture bindings");
            if (renderStateIndex < renderStates.size())
            {
                ++expectedPipelines;
            }
            resources.GetMaterial(renderStateMaterial).parameters.roughness = 0.2f;
            return;
        }
        resources.UpdateTexturedMaterial(renderStateMaterial, originalMaterial);
        World roundTripWorld;
        SceneSerializer::EntityDescription entity;
        entity.tag = "Inline render state";
        entity.transform = {{0, 0, 0}, {0, 0, 0}, {1, 1, 1}};
        entity.mesh.emplace();
        entity.mesh->source = "primitive";
        entity.mesh->primitive = "cube";
        entity.mesh->material = description;
        entity.renderOrder = RenderOrderComponent{17};
        SceneSerializer::CreateEntity(roundTripWorld, resources, entity);
        const auto scenePath = AssetPaths::ToUtf8(output / "Inline.json");
        SceneSerializer::Save(roundTripWorld, scenePath, engine.GetAssetRoot());
        const auto restored = SceneSerializer::Read(scenePath);
        Check(restored.entities.front().mesh->material->surface->renderState == state &&
            restored.entities.front().renderOrder->layer == 17, "Inline state or submission order did not survive scene save/load");
        const auto invalidPath = output / "Invalid.lsmaterial";
        for (const char* field : {"depthCompare", "sourceColor", "destinationColor", "colorOperation", "sourceAlpha", "destinationAlpha", "alphaOperation"})
        {
            std::ofstream file(invalidPath);
            file << "{\"version\":1,\"material\":{\"surface\":{\"renderState\":{\"" << field << "\":\"InvalidValue\"}}}}";
            file.close();
            bool rejected = false;
            try
            {
                SceneSerializer::ReadMaterialAsset(invalidPath);
            }
            catch (const std::exception& error)
            {
                const std::string diagnostic = error.what();
                rejected = diagnostic.find("Invalid.lsmaterial") != std::string::npos && diagnostic.find(field) != std::string::npos;
            }
            Check(rejected, "Invalid enum diagnostic omitted its file or field");
        }
        MaterialRenderState invalid;
        invalid.sourceAlpha = static_cast<BlendFactor>(999);
        bool rejected = false;
        try
        {
            resources.SetMaterialRenderState(renderStateMaterial, invalid);
        }
        catch (const std::invalid_argument&)
        {
            rejected = true;
        }
        Check(rejected && resources.GetMaterial(renderStateMaterial).base->renderState == originalMaterial.surface->renderState,
            "Invalid API state was accepted or mutated the material");
        CheckDebugLayer(renderer);
        std::cout << "RENDER_STATE_CACHE_ROUNDTRIP_LIVE_PASS unique=" << renderStates.size()
            << " passes=2 created=" << expectedPipelines << std::endl;
        if (!engine.IsStandalone())
        {
            Editor_OpenMaterial(context, "Assets/MaterialRenderStatesDemo/AlphaBlue.lsmaterial");
        }
        stage = 12;
        frames = 0;
        return;
    }
    if (stage == 12 && ++frames >= 10)
    {
        CheckDebugLayer(renderer);
        ComPtr<ID3D12InfoQueue> debugQueue;
        const bool debugLayerAvailable = SUCCEEDED(renderer.GetImGuiBindings().Device->QueryInterface(IID_PPV_ARGS(&debugQueue)));
        std::cout << "RENDER_STATE_D3D12_VALIDATION " << (debugLayerAvailable ? "available, errors=0" : "unavailable") << std::endl;
        if (!engine.IsStandalone())
        {
            Check(context.materialPreviewMesh != 0, "Material Editor preview did not draw the blended material");
            Check(std::filesystem::is_regular_file(output / "material-editor.bmp"), "Render State editor preview capture missing");
            std::cout << "RENDER_STATE_MATERIAL_EDITOR_PASS " << AssetPaths::ToUtf8(output / "material-editor.bmp") << std::endl;
        }
        std::cout << (engine.IsStandalone() ? "RENDER_STATES_STANDALONE_PASS " : "RENDER_STATES_EDITOR_PASS ")
            << AssetPaths::ToUtf8(output / "editor.bmp") << std::endl;
        PostQuitMessage(0);
        stage = 13;
    }
}
