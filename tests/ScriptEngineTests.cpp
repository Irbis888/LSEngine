#include "Engine.h"
#include "D3DRenderAdapter.h"
#include "ScriptSystem.h"
#include "SceneSerializer.h"
#include "AssetPaths.h"
#include "Editor/EditorSceneIO.h"
#include "Editor/EditorContext.h"
#include "PointerPicking.h"
#if defined(LSENGINE_WITH_NAVIGATION)
#include "Navigation/NavigationGeometry.h"
#include "Navigation/NavigationSystem.h"
#endif
#include <d3d12sdklayers.h>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <thread>
#include <chrono>
#include <algorithm>

namespace fs = std::filesystem;
static bool captureInput = false;
namespace ImGuiBridge
{
    bool WantsCaptureInput()
    {
        return captureInput;
    }

    bool IsCameraRotationAllowed()
    {
        return true;
    }
}
bool Editor_IsPhysicsEnabled() { return false; }
static void Check(bool condition, const char* message) { if (!condition) throw std::runtime_error(message); }
static void Write(const fs::path& path, const std::string& text)
{
    fs::create_directories(path.parent_path());
    std::ofstream file(path, std::ios::binary); file << text;
    Check(file.good(), "Could not create Lua fixture");
}
static entt::entity Find(entt::registry& registry, const std::string& tag)
{
    for (auto entity : registry.view<TagComponent>()) if (registry.get<TagComponent>(entity).tag == tag) return entity;
    return entt::null;
}
static entt::entity Add(Engine& engine, const std::string& tag, const std::string& file)
{
    auto& registry = engine.GetRegistry();
    const auto entity = registry.create();
    registry.emplace<TagComponent>(entity, tag);
    registry.emplace<TransformComponent>(entity, glm::vec3(0), glm::vec3(0), glm::vec3(1));
    if (!file.empty()) registry.emplace<ScriptComponent>(entity, "Scripts/" + file, true, ScriptParameters{});
    return entity;
}

static void TestPointerPicking(const fs::path& assets, bool geometryOnly = false)
{
    const auto center = MakeViewportPointer({400.0f, 300.0f}, {800.0f, 600.0f});
    Check(center && center->viewportUV == glm::vec2(0.5f), "Center pointer conversion failed");
    Check(!MakeViewportPointer({800.0f, 300.0f}, {800.0f, 600.0f}), "Right edge must be outside");
    Check(!MakeViewportPointer({-1.0f, 300.0f}, {800.0f, 600.0f}), "Negative pointer accepted");
    Check(!MakeViewportPointer({0.0f, 0.0f}, {0.0f, 600.0f}), "Empty viewport accepted");
    const auto highDpi = MakeViewportPointer({800.0f, 600.0f}, {1600.0f, 1200.0f});
    Check(highDpi && highDpi->viewportUV == center->viewportUV && highDpi->aspectRatio == center->aspectRatio,
        "DPI scaling changed the pointer ray");

    entt::registry registry;
    ResourceManager resources;
    const auto camera = registry.create();
    registry.emplace<TagComponent>(camera, "PointerCamera");
    auto& cameraTransform = registry.emplace<TransformComponent>(camera, glm::vec3(0), glm::vec3(0), glm::vec3(1));
    auto& cameraComponent = registry.emplace<CameraComponent>(camera);
    cameraComponent.fov = glm::half_pi<float>();
    cameraComponent.nearZ = 0.1f;
    cameraComponent.farZ = 100.0f;
    cameraComponent.aspectRatio = 9.0f; // Cached camera aspect must not override render-target aspect.
    const auto ray = PointerPicking::MakeRay(*center, cameraComponent, cameraTransform);
    Check(ray && glm::length(ray->direction - glm::vec3(0, 0, 1)) < 0.0001f, "Center ray is not camera forward");
    Check(!PointerPicking::IntersectTriangle(*ray, {-0.5f, 1.5f, 2.0f}, {1.5f, -0.5f, 2.0f},
        {1.5f, 1.5f, 2.0f}, true, false, ray->farDistance), "AABB overlap alone must not count as a triangle hit");
    const auto wide = PointerPicking::MakeRay({{0.75f, 0.5f}, 2.0f}, cameraComponent, cameraTransform);
    const auto square = PointerPicking::MakeRay({{0.75f, 0.5f}, 1.0f}, cameraComponent, cameraTransform);
    Check(wide && square && wide->direction.x > square->direction.x &&
        std::abs(glm::length(wide->direction) - 1.0f) < 0.0001f, "Aspect or ray normalization is incorrect");
    cameraTransform.rotation.y = glm::half_pi<float>();
    const auto rotated = PointerPicking::MakeRay(*center, cameraComponent, cameraTransform);
    Check(rotated && glm::length(rotated->direction - glm::vec3(1, 0, 0)) < 0.0001f, "Camera rotation was ignored");
    cameraTransform.rotation = glm::vec3(0);

    const auto material = resources.CreateSolidMaterial("Pointer test", glm::vec3(1), 0.5f);
    const auto mesh = resources.CreateCube(material);
    const auto addMesh = [&](const char* name, glm::vec3 position, glm::vec3 rotation, glm::vec3 scale)
    {
        const auto entity = registry.create();
        registry.emplace<TagComponent>(entity, name);
        registry.emplace<TransformComponent>(entity, position, rotation, scale);
        registry.emplace<MeshComponent>(entity, mesh);
        return entity;
    };
    const auto farEntity = addMesh("Far", {0, 0, 8}, {0, 0, 0}, {2, 2, 2});
    const auto nearEntity = addMesh("Near", {0, 0, 4}, {0, 0.3f, 0.2f}, {1, 2, 0.5f});
    const auto outside = addMesh("Outside", {10, 0, 2}, {0, 0, 0}, {1, 1, 1});
    const auto invisible = registry.create();
    registry.emplace<TransformComponent>(invisible, glm::vec3(0, 0, 2), glm::vec3(0), glm::vec3(1));
    registry.emplace<RigidbodyComponent>(invisible);
    const auto pick = [&]
    {
        float closest = ray->farDistance;
        return PointerPicking::PickMeshes(registry, resources, *ray, closest);
    };
    Check(pick() == nearEntity, "Closest transformed visual mesh was not selected");
    registry.get<TransformComponent>(nearEntity).position.x = 5.0f;
    Check(pick() == farEntity, "Moving a mesh away did not expose the rear mesh");
    registry.get<TransformComponent>(nearEntity).position.x = 0.0f;
    registry.get<TransformComponent>(nearEntity).scale.x = -1.0f;
    Check(pick() == nearEntity, "Mirrored mesh was not picked");
    registry.get<TransformComponent>(nearEntity).scale.x = 1.0f;
    cameraComponent.farZ = 3.0f;
    const auto shortRay = PointerPicking::MakeRay(*center, cameraComponent, cameraTransform);
    float closest = shortRay->farDistance;
    Check(PointerPicking::PickMeshes(registry, resources, *shortRay, closest) == entt::null, "Far clip plane ignored");
    cameraComponent.farZ = 100.0f;
    cameraComponent.nearZ = 6.0f;
    const auto nearClipped = PointerPicking::MakeRay(*center, cameraComponent, cameraTransform);
    closest = nearClipped->farDistance;
    Check(PointerPicking::PickMeshes(registry, resources, *nearClipped, closest) == farEntity, "Near clip plane ignored");
    cameraComponent.nearZ = 0.1f;
    std::cout << "PASS: pointer geometry, viewport boundaries, DPI, camera rotation, aspect, occlusion and clipping\n";
    if (geometryOnly)
    {
        return;
    }

    Write(assets / "Scripts/PointerTest.lua", R"(return {
        OnUpdate = function(self)
            local camera = Entity.FindByName("PointerCamera")
            local origin, direction = Input.GetPointerRay(camera)
            local hovered = Input.GetHoveredEntity(camera)
            local clickOrigin, clickDirection = Input.GetClickRay(camera)
            local expected = self.entity:GetPosition()
            if expected.x == 0 then
                assert(origin == nil and direction == nil and hovered == nil)
            else
                assert(origin and direction and math.abs(direction.z - 1) < 0.0001)
                assert(hovered and hovered:HasRigidbody() == false)
                assert(hovered == Entity.FindByName(expected.x == 1 and "Near" or "Far"))
            end
            if expected.y == 1 then
                assert(clickOrigin and clickDirection and math.abs(clickDirection.z - 1) < 0.0001)
            else
                assert(clickOrigin == nil and clickDirection == nil)
            end
        end
    })");
    ScriptRuntime runtime(assets);
    runtime.SetResources(&resources);
    runtime.Bind(registry);
    ScriptComponent script;
    script.path = "Scripts/PointerTest.lua";
    auto instance = runtime.Create(invisible, script);
    const auto update = [&](float expectedHit, bool click, std::optional<ViewportPointer> pointer)
    {
        registry.get<TransformComponent>(invisible).position = {expectedHit, click ? 1.0f : 0.0f, 0.0f};
        runtime.SetInput(InputState{}, false, true);
        runtime.SetClick(click ? center : std::nullopt);
        runtime.SetPointer(pointer);
        Check(runtime.Call(instance, "OnUpdate"), "Lua pointer/click API regression");
    };
    update(1.0f, false, center);
    update(1.0f, true, center);
    registry.destroy(nearEntity);
    update(2.0f, false, center);
    update(0.0f, false, std::nullopt); // Outside, focus loss or editor interception.
    update(0.0f, true, std::nullopt); // Click is independent from the hover sample.
    runtime.Release(instance);
    runtime.Unbind();
    registry.destroy(outside);
    std::cout << "PASS: pointer ray, visual mesh hover, clipping, DPI and legacy click ray\n";
}

int main(int argc, char** argv)
{
    try
    {
        Check(argc == 3 || (argc == 4 && std::string_view(argv[3]) == "--pointer-geometry-only"),
            "Expected project and fixture root, optionally --pointer-geometry-only");
        const auto project = fs::absolute(AssetPaths::FromUtf8(argv[1]));
        const auto fixtures = fs::absolute(AssetPaths::FromUtf8(argv[2]));
        if (argc == 4)
        {
            TestPointerPicking(fixtures, true);
            return 0;
        }
        const auto assets = fixtures / L"Lua assets тест";
        fs::create_directories(assets / "Scenes"); fs::create_directories(assets / "Scripts");
        fs::copy(project / "Scripts", assets / "Scripts", fs::copy_options::recursive | fs::copy_options::overwrite_existing);
        fs::copy_file(project / "Scenes/LuaDemo.json", assets / "Scenes/LuaDemo.json", fs::copy_options::overwrite_existing);
        TestPointerPicking(assets);
#if defined(LSENGINE_WITH_NAVIGATION)
        fs::copy_file(project / "Scenes/NavigationDemo.json", assets / "Scenes/NavigationDemo.json",
            fs::copy_options::overwrite_existing);
#endif
        auto variedCase = AssetPaths::ToUtf8(assets / "Scripts/Rotate.lua");
        for (auto& c : variedCase) if (c >= 'A' && c <= 'Z') c = char(c + 'a' - 'A');
        Check(AssetPaths::ScriptPath(assets, variedCase).starts_with("Scripts/"), "Windows path case broke relative script paths");
#if !defined(LSENGINE_WITH_NAVIGATION)
        {
            Write(assets / "Scripts/NavAbsent.lua", R"(return {OnInit=function(self)
assert(Nav == nil)
end})");
            entt::registry registry;
            ScriptRuntime runtime(assets);
            runtime.Bind(registry);
            const auto entity = registry.create();
            registry.emplace<TransformComponent>(entity, glm::vec3(0), glm::vec3(0), glm::vec3(1));
            ScriptComponent component;
            component.path = "Scripts/NavAbsent.lua";
            auto instance = runtime.Create(entity, component);
            Check(!instance.failed && runtime.Call(instance, "OnInit"),
                "Navigation-off Lua environment unexpectedly exposes Nav");
            runtime.Release(instance);
            runtime.Unbind();
            std::cout << "PASS: navigation-off Lua environment has no Nav global\n";
        }
#endif
        {
            // A burst initializes all instances within one clock tick. Their default RNGs
            // must differ even though the Lua script and spawn position are identical.
            entt::registry particles;
            ScriptRuntime runtime(project); runtime.Bind(particles);
            std::vector<ScriptRuntime::Instance> instances;
            std::vector<glm::vec3> positions;
            for (int i = 0; i < 24; ++i)
            {
                const auto entity = particles.create();
                particles.emplace<TransformComponent>(entity, glm::vec3(13,1.2f,0), glm::vec3(0), glm::vec3(1));
                ScriptComponent script;
                script.path = "Games/BallField/Scripts/Confetti.lua";
                instances.push_back(runtime.Create(entity, script));
                auto& instance = instances.back();
                Check(!instance.failed && runtime.Call(instance, "OnInit") && runtime.Call(instance, "OnUpdate", .05f),
                    "Confetti script failed");
                const auto position = particles.get<TransformComponent>(entity).position;
                Check(std::find(positions.begin(), positions.end(), position) == positions.end(),
                    "Confetti instances overlap: default Lua RNG streams are identical");
                positions.push_back(position);
            }
            for (auto& instance : instances) runtime.Release(instance);
            runtime.Unbind();
            std::cout << "PASS: 24 confetti instances follow distinct trajectories without explicit randomseed\n";
        }
        Check(AssetPaths::ScriptPath(assets, "Games/Test/Scripts/Package.lua") == "Games/Test/Scripts/Package.lua",
            "Game-local script directory rejected");
        Check(AssetPaths::PrefabPath(assets, "Games/Test/Prefabs/Item.json") == "Games/Test/Prefabs/Item.json",
            "Game-local prefab directory rejected");
        for (const auto* path : { "Games/Test/Package.lua", "Games/Scripts/Package.lua",
            "Games/Test/Scripts/../../Other/Package.lua", "Scripts/../Outside.lua" })
        {
            bool rejected = false;
            try { AssetPaths::ScriptPath(assets, path); } catch (const std::exception&) { rejected = true; }
            Check(rejected, "Script outside an allowed directory accepted");
        }
        bool rejected = false;
        try { AssetPaths::ScriptPath(assets, AssetPaths::ToUtf8(fixtures / "Scripts/Outside.lua")); }
        catch (const std::exception&) { rejected = true; }
        Check(rejected, "Script outside the asset root accepted");
        Write(assets / "Games/Test/Scripts/Package.lua", R"(return {OnInit=function(self)
Entity.Spawn('Games/Test/Prefabs/Item.json',Vec3(2,3,4)) end})");
        Write(assets / "Games/Test/Scripts/Mark.lua", R"(return {OnInit=function(self)
self.entity:SetPosition(self.entity:GetPosition()+Vec3(0,2,0)) end})");
        Write(assets / "Games/Test/Prefabs/Item.json", R"({"tag":"PackageItem",
"script":{"path":"Games/Test/Scripts/Mark.lua"}})");
        Write(assets / "Games/Test/Scenes/Package.json", R"({"version":1,"entities":[{"tag":"Package",
"script":{"path":"Games/Test/Scripts/Package.lua"}}]})");
        fs::current_path(project); // Shader paths belong to the real renderer.
        const auto instance = GetModuleHandleW(nullptr);
        WNDCLASSW cls{}; cls.hInstance = instance; cls.lpfnWndProc = DefWindowProcW; cls.lpszClassName = L"LuaEngineTests";
        Check(RegisterClassW(&cls) != 0, "Window registration failed");
        const auto window = CreateWindowW(cls.lpszClassName, L"Lua engine integration", WS_OVERLAPPEDWINDOW,
            0, 0, 96, 96, nullptr, nullptr, instance, nullptr);
        Check(window != nullptr, "Could not create test window");
        {
            D3DRenderAdapter renderer; renderer.Init(window, 96, 96);
            GameTimer timer; timer.Reset(); timer.Tick();
            Engine engine(&renderer, assets); engine.Init(timer);
            EditorContext editor; editor.engine = &engine; editor.registry = &engine.GetRegistry(); editor.resources = &engine.GetResources();
            InputState input{};
            double updateDt = 0;
            const auto frame = [&](int fixedSteps = 1)
            {
                std::this_thread::sleep_for(std::chrono::milliseconds(2)); timer.Tick();
                FrameContext context{ timer, input, 1.0f / 60 };
                for (int i = 0; i < fixedSteps; ++i) engine.PhysicsUpdate(context);
                renderer.BeginFrame(); engine.Update(context); engine.Draw(context); renderer.EndFrame();
                updateDt += timer.DeltaTime();
                std::fill(std::begin(input.keysPressed), std::end(input.keysPressed), false);
                std::fill(std::begin(input.keysReleased), std::end(input.keysReleased), false);
            };
            const auto waitScene = [&]
            {
                const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(20);
                while (engine.IsSceneLoading() && std::chrono::steady_clock::now() < deadline) frame();
                Check(!engine.IsSceneLoading() && engine.GetSceneLoadProgress().error.empty(), "Scene failed to load");
            };
            waitScene();
            std::string error;
            Check(engine.LoadScene("Games/Test/Scenes/Package.json", error), "Game-local scene request rejected"); waitScene();
            Check(engine.SaveScene("Games/Test/Scenes/RoundTrip.json", error), "Game-local script paths could not be saved");
            Check(engine.LoadScene("Games/Test/Scenes/RoundTrip.json", error), "Saved game scene request rejected"); waitScene();
            Check(engine.BeginPlay(error), "Game-local scripts could not start");
            frame(); frame();
            const auto packageItem = Find(engine.GetRegistry(), "PackageItem");
            Check(packageItem != entt::null && engine.GetScripts().GetError(packageItem).empty() &&
                engine.GetRegistry().get<TransformComponent>(packageItem).position == glm::vec3(2,5,4),
                "Game-local prefab or its script failed after scene round-trip");
            engine.EndPlay();
            Check(engine.LoadScene("Scenes/LuaDemo.json", error), "Lua demo request rejected"); waitScene();
            {
                // Editor save is portable: mesh descriptions instead of session ids, script overrides kept.
                Check(engine.GetScenePath() == "Scenes/LuaDemo.json", "Loaded scene path was not recorded");
                auto& registry = engine.GetRegistry();
                const auto count = [&] { size_t n = 0; for (auto e : registry.view<TagComponent>()) { (void)e; ++n; } return n; };
                const auto radius = [&] { return std::get<double>(registry.get<ScriptComponent>(Find(registry, "FlyingSphere")).parameters.at("radius")); };
                const size_t entities = count(); const double flightRadius = radius();
                size_t runtimeOnly = 99;
                Check(engine.SaveScene("Scenes/RoundTrip.json", error, false, &runtimeOnly) && runtimeOnly == 0,
                    "Editor save could not describe every mesh");
                std::ifstream saved(assets / "Scenes/RoundTrip.json");
                const std::string text((std::istreambuf_iterator<char>(saved)), {});
                Check(text.find("\"id\"") == std::string::npos && text.find("\"primitive\"") != std::string::npos,
                    "Editor save wrote session mesh ids instead of mesh sources");
                Check(engine.LoadScene("Scenes/RoundTrip.json", error), "Saved scene request rejected"); waitScene();
                Check(count() == entities && radius() == flightRadius, "Saved scene lost entities or script parameters");
                Check(engine.GetScenePath() == "Scenes/RoundTrip.json", "Scene path did not follow the loaded file");
                Check(engine.LoadScene("Scenes/LuaDemo.json", error), "Lua demo reload rejected"); waitScene();
            }
            auto& reg = engine.GetRegistry();
            const auto slow = Find(reg, "SpinnerSlow"), fast = Find(reg, "SpinnerFast");
            Check(slow != entt::null && fast != entt::null, "Lua demo did not publish entities");
            const auto flying = Find(reg, "FlyingSphere");
            Check(flying != entt::null, "Flying sphere missing from Lua demo");
            const auto flightStart = reg.get<TransformComponent>(flying).position;
            for (int i = 0; i < 3; ++i) frame();
            Check(reg.get<TransformComponent>(slow).rotation == glm::vec3(0), "Script ran in Edit");
            Check(reg.get<TransformComponent>(flying).position == flightStart, "Flying sphere moved in Edit");
            EditorSceneIO::BeginPlay(editor);
            Check(editor.mode == EditorMode::Play && engine.IsPlaying(), "Actual editor BeginPlay failed");
            updateDt = 0;
            for (int i = 0; i < 5; ++i) frame(3);
            Check(std::abs(reg.get<TransformComponent>(slow).rotation.y - updateDt * .6) < 1e-4,
                "OnUpdate dt or first spinner parameter incorrect");
            Check(std::abs(reg.get<TransformComponent>(fast).rotation.x + updateDt * 1.8) < 1e-4,
                "Shared file instances did not keep different parameters");
            const auto& flightParams = reg.get<ScriptComponent>(flying).parameters;
            const auto center = std::get<glm::vec3>(flightParams.at("center"));
            const double radius = std::get<double>(flightParams.at("radius"));
            const double angle = updateDt * std::get<double>(flightParams.at("angularSpeed"));
            const auto position = reg.get<TransformComponent>(flying).position;
            Check(glm::length(position - (center + glm::vec3(float(radius * std::cos(angle)), 0,
                float(radius * std::sin(angle))))) < 1e-4f, "Lua circular flight formula or frame dt incorrect");
            Check(glm::length(position - flightStart) > 0, "Flying sphere did not move in Play");
            input.keysPressed['O'] = true; frame();
            const auto door = Find(reg, "Door"); const auto oldDoorY = reg.get<TransformComponent>(door).position.y;
            for (int i = 0; i < 10; ++i) frame();
            Check(reg.get<TransformComponent>(door).position.y > oldDoorY, "Demo event did not open door");
            const auto keyboard = Find(reg, "KeyboardCube");
            const float oldX = reg.get<TransformComponent>(keyboard).position.x;
            input.keys[VK_RIGHT] = true; captureInput = true; frame();
            Check(reg.get<TransformComponent>(keyboard).position.x == oldX, "Editor-captured keyboard reached Lua");
            captureInput = false; frame(); input.keys[VK_RIGHT] = false;
            Check(reg.get<TransformComponent>(keyboard).position.x > oldX, "InputState key-down did not reach Lua");
            input.keysPressed['X'] = true; frame();
            Check(Find(reg, "DeleteMe") == entt::null, "Demo deferred deletion did not execute");
            const auto oldSession = engine.GetScripts().GetRuntime().Reference(slow);
            EditorSceneIO::EndPlay(editor);
            Check(!engine.IsPlaying() && editor.mode == EditorMode::Edit, "Stop left scripts active");
            Check(!engine.GetScripts().GetRuntime().Valid(oldSession), "Stop did not invalidate entity references");
            waitScene();
            Check(Find(reg, "DeleteMe") != entt::null, "Stop did not restore deleted entity");
            Check(engine.GetScenePath() == "Scenes/LuaDemo.json", "Play snapshot restore replaced the scene path");
            Check(reg.get<TransformComponent>(Find(reg, "FlyingSphere")).position == flightStart,
                "Stop did not restore flying sphere's position");
            const auto restoredSlow = Find(reg, "SpinnerSlow");
            Check(reg.get<TransformComponent>(restoredSlow).rotation == glm::vec3(0), "Snapshot rotation was not restored");
            Check(std::get<std::string>(reg.get<ScriptComponent>(restoredSlow).parameters.at("label")) == "slow independent instance",
                "String parameter did not round-trip");
            Check(std::get<glm::vec3>(reg.get<ScriptComponent>(restoredSlow).parameters.at("axis")) == glm::vec3(0,1,0),
                "Vec3 parameter did not round-trip");
            EditorSceneIO::BeginPlay(editor); frame();
            Check(engine.IsPlaying(), "Second Play failed"); EditorSceneIO::EndPlay(editor); waitScene();
            std::cout << "PASS: real D3D12 frames, demo, editor Play/Stop/Play, dt, parameters, input capture, events, deletion and restore\n";

            Write(assets / "Scripts/State.lua", R"(privateGlobal = 0; local privateLocal = 0
return { parameters={speed=1}, OnInit=function(self) assert(self.entity.__index==nil); math.randomseed(42);
self.entity:SetScale(self.entity:GetScale()+Vec3(1,0,0)) end,
OnUpdate=function(self,dt) privateGlobal=privateGlobal+1; privateLocal=privateLocal+1;
 self.entity:SetPosition(Vec3(privateGlobal,privateLocal,dt*self.params.speed));
 self.entity:SetRotation(Vec3(math.random(),0,0)) end })");
            Write(assets / "Scripts/Receiver.lua", R"(return {OnEvent=function(self,name,payload,sender)
if name=='First' then assert(payload.value==1 and payload.pos.x==1 and payload.flag and payload.text=='ok');
 self.entity:SetPosition(Vec3(1,0,0)); self.entity:SendEvent('Second',{})
else self.entity:SetPosition(Vec3(2,0,0)) end end})");
            Write(assets / "Scripts/Sender.lua", R"(return {OnInit=function(self) self.sent=false end, OnUpdate=function(self,dt)
if not self.sent then local payload={value=1,pos=Vec3(1,2,3),flag=true,text='ok'};
 Entity.FindByName('Receiver'):SendEvent('First',payload); payload.value=99;payload.pos.x=99;self.sent=true end end})");
            Write(assets / "Scripts/Fixed.lua", R"(return {OnInit=function(self) self.presses=0 end,
OnUpdate=function(self,dt) if Input.IsKeyPressed(Key.Space) then self.presses=self.presses+1 end end,
OnFixedUpdate=function(self,dt) assert(math.abs(dt-1/60)<0.000001); assert(not Input.IsKeyPressed(Key.Space));
 local p=self.entity:GetPosition(); self.entity:SetPosition(Vec3(p.x+1,self.presses,dt)); end})");
            Write(assets / "Scripts/Cleanup.lua", R"(return {OnDestroy=function(self)
assert(self.entity:IsValid()); local p=self.entity:GetPosition();local marker=Entity.FindByName('CleanupMarker');
marker:SetPosition(marker:GetPosition()+Vec3(1,0,0)) end})");
            Write(assets / "Scripts/Loop.lua", "return {OnUpdate=function(self,dt) while true do end end}");
            Write(assets / "Scripts/Error.lua", "return {OnUpdate=function(self,dt) error('deliberate callback failure') end}");
            Write(assets / "Scripts/Syntax.lua", "return { OnUpdate = this is invalid Lua }");
            Write(assets / "Scripts/TopLoop.lua", "while true do end");
            Write(assets / "Scripts/Metadata.lua", "Entity.FindByName('Door'):Destroy(); return {}");
            Write(assets / "Scripts/Impulse.lua", R"(return {OnInit=function(self) self.applied=false end,
OnFixedUpdate=function(self,dt) if not self.applied then self.entity:ApplyImpulse(Vec3(4,0,0)); self.applied=true end end})");
            Write(assets / AssetPaths::FromUtf8("Scripts/Юникод.lua"), "return {OnUpdate=function(self,dt) self.entity:SetScale(Vec3(3,4,5)) end}");
            const auto a = Add(engine, "StateA", "State.lua"), b = Add(engine, "StateB", "State.lua");
            const auto receiver = Add(engine, "Receiver", "Receiver.lua"); Add(engine, "Sender", "Sender.lua");
            const auto fixed = Add(engine, "Fixed", "Fixed.lua");
            const auto marker = Add(engine, "CleanupMarker", ""); const auto cleanup = Add(engine, "Cleanup", "Cleanup.lua");
            const auto loop = Add(engine, "Loop", "Loop.lua"), failed = Add(engine, "Error", "Error.lua");
            const auto syntax = Add(engine, "Syntax", "Syntax.lua"), missing = Add(engine, "Missing", "Missing.lua");
            const auto unicode = Add(engine, "Unicode", "Юникод.lua");
            const auto impulseBody = Add(engine, "ImpulseDynamic", "Impulse.lua");
            auto& dynamicBody = reg.emplace<RigidbodyComponent>(impulseBody);
            dynamicBody.mass = 2; dynamicBody.useGravity = false;
            const auto staticBody = Add(engine, "ImpulseStatic", "Impulse.lua");
            reg.emplace<RigidbodyComponent>(staticBody).type = RigidbodyType::Static;
            Check(!engine.GetScripts().Describe("Scripts/TopLoop.lua").error.empty(), "Metadata infinite loop was not stopped");
            Check(!engine.GetScripts().Describe("Scripts/Metadata.lua").error.empty(), "Metadata could access mutable scene API");
            Check(Find(reg, "Door") != entt::null, "Metadata deleted a scene entity");
            Check(engine.BeginPlay(error), "Fixture Play failed");
            input.keysPressed[VK_SPACE] = true; frame(3);
            Check(reg.get<TransformComponent>(a).position.x == 1 && reg.get<TransformComponent>(b).position.x == 1,
                "Per-file globals/locals leaked between instances");
            Check(reg.get<TransformComponent>(a).rotation.x == reg.get<TransformComponent>(b).rotation.x,
                "math.random/randomseed state leaked between instances");
            Check(reg.get<TransformComponent>(receiver).position.x == 1, "Payload was not copied or event delivery recursed");
            Check(reg.get<TransformComponent>(fixed).position.x == 3 && reg.get<TransformComponent>(fixed).position.y == 0,
                "OnFixedUpdate did not run before physics with fixed dt");
            Check(reg.get<RigidbodyComponent>(impulseBody).velocity.x == 2 &&
                std::abs(reg.get<TransformComponent>(impulseBody).position.x - .1f) < 1e-5f,
                "Impulse ignored inverse mass or ran after integration");
            Check(reg.get<RigidbodyComponent>(staticBody).velocity == glm::vec3(0), "Impulse moved a static body");
            Check(reg.get<TransformComponent>(unicode).scale == glm::vec3(3,4,5), "Unicode Lua filename did not execute");
            reg.get<ScriptComponent>(a).enabled = false; frame(3);
            Check(reg.get<TransformComponent>(receiver).position.x == 2, "Event emitted by an event was not deferred to next pass");
            Check(reg.get<TransformComponent>(a).position.x == 1 && reg.get<TransformComponent>(b).position.x == 2,
                "Disabled instance received an update or shared globals");
            Check(reg.get<TransformComponent>(fixed).position.y == 1, "One key press was repeated/lost across fixed steps");
            reg.get<ScriptComponent>(a).enabled = true; frame();
            Check(reg.get<TransformComponent>(a).position.x == 2 && reg.get<TransformComponent>(a).scale.x == 2,
                "Re-enable reset state or called OnInit twice");
            Check(engine.GetScripts().GetError(loop).find("instruction limit") != std::string::npos, "Infinite callback was not stopped");
            Check(engine.GetScripts().GetError(failed).find("stack traceback") != std::string::npos, "Callback error lacks traceback");
            Check(engine.GetScripts().GetError(syntax).find("Syntax") != std::string::npos &&
                engine.GetScripts().GetError(missing).find("Missing.lua") != std::string::npos, "Missing/syntax errors lack entity/path");
            reg.remove<ScriptComponent>(cleanup);
            Check(reg.get<TransformComponent>(marker).position.x == 1, "Component removal did not call OnDestroy before removal");
            const auto stale = engine.GetScripts().GetRuntime().Reference(cleanup);
            engine.GetScripts().DestroyEntity(cleanup);
            const auto replacement = Add(engine, "Replacement", "");
            Check(!engine.GetScripts().GetRuntime().Valid(stale), "Entity version reuse accepted a stale reference");
            (void)replacement;
            Write(assets / "Scripts/Stale.lua", R"(return {OnInit=function(self) self.old=Entity.FindByName('Victim') end,
OnUpdate=function(self,dt) if self.old:IsValid() then self.old:Destroy() else self.old:GetPosition() end end})");
            Add(engine, "Victim", "Cleanup.lua"); const auto observer = Add(engine, "Observer", "Stale.lua");
            frame(); frame();
            Check(engine.GetScripts().GetError(observer).find("deleted") != std::string::npos, "Stale Lua userdata did not report a protected error");
            Check(reg.get<TransformComponent>(marker).position.x == 2, "Entity deletion OnDestroy did not see intact components");
            const auto raw = Add(engine, "RawDestroy", "Cleanup.lua"); frame();
            reg.destroy(raw);
            Check(reg.get<TransformComponent>(marker).position.x == 3, "Direct EnTT destruction removed API components before OnDestroy");
            Write(assets / "Prefabs/Spawned.json", R"({"tag":"Spawned","transform":{"scale":[2,2,2]},
"mesh":{"source":"primitive","primitive":"cube","material":{"color":[1,0,0]}},
"script":{"path":"Scripts/SpawnedMark.lua","parameters":{"lift":{"type":"number","value":1}}}})");
            Write(assets / "Scripts/SpawnedMark.lua", R"(return {parameters={lift=0},
OnInit=function(self) self.entity:SetPosition(self.entity:GetPosition()+Vec3(0,self.params.lift,0)) end})");
            Write(assets / "Scripts/Spawner.lua", R"(return {OnInit=function(self) self.n=0 end, OnUpdate=function(self,dt)
self.n=self.n+1
if self.n==1 then self.a=Entity.Spawn('Prefabs/Spawned.json',Vec3(5,0,0)); Entity.Spawn('Prefabs/Spawned.json',Vec3(6,0,0),{lift=7})
elseif self.n==3 then assert(self.a:GetScale().x==2); self.a:Destroy() end end})");
            Write(assets / "Scripts/SpawnEarly.lua", "return {OnInit=function(self) Entity.Spawn('Prefabs/Spawned.json',Vec3()):GetPosition() end}");
            Write(assets / "Scripts/SpawnOutside.lua", "return {OnInit=function(self) Entity.Spawn('Scenes/LuaDemo.json',Vec3()) end}");
            const auto spawner = Add(engine, "Spawner", "Spawner.lua");
            const auto early = Add(engine, "SpawnEarly", "SpawnEarly.lua"), outside = Add(engine, "SpawnOutside", "SpawnOutside.lua");
            const auto spawned = [&]
            {
                std::vector<entt::entity> result;
                for (auto entity : reg.view<TagComponent>()) if (reg.get<TagComponent>(entity).tag == "Spawned" && reg.get<TransformComponent>(entity).position.x > 4) result.push_back(entity);
                std::sort(result.begin(), result.end(), [&](auto x, auto y)
                    { return reg.get<TransformComponent>(x).position.x < reg.get<TransformComponent>(y).position.x; });
                return result;
            };
            frame(); frame();
            auto copies = spawned();
            Check(copies.size() == 2, "Entity.Spawn did not create both prefab instances");
            Check(reg.get<TransformComponent>(copies[0]).position == glm::vec3(5,1,0) &&
                reg.get<TransformComponent>(copies[1]).position == glm::vec3(6,7,0), "Prefab script defaults/overrides or spawn position wrong");
            Check(reg.get<MeshComponent>(copies[0]).meshID == reg.get<MeshComponent>(copies[1]).meshID,
                "Repeated spawns created new mesh resources");
            frame();
            Check(engine.GetScripts().GetError(spawner).empty(), engine.GetScripts().GetError(spawner).c_str());
            Check(spawned().size() == 1, "Destroy on a spawned entity did not remove it");
            Check(engine.GetScripts().GetError(early).find("next update") != std::string::npos, "Early access to a spawned entity lacked a clear error");
            Check(engine.GetScripts().GetError(outside).find("Prefabs") != std::string::npos, "Spawn accepted a path outside Prefabs/");
            const auto oldSceneRef = engine.GetScripts().GetRuntime().Reference(b);
            Check(engine.LoadScene("Scenes/LuaDemo.json", error), "Play scene switch was rejected"); waitScene();
            Check(engine.IsPlaying() && !engine.GetScripts().GetRuntime().Valid(oldSceneRef), "Scene swap retained old instances/references");
            Check(engine.GetScripts().GetStatus(Find(reg,"SpinnerSlow")) == "Running", "New scene scripts did not start after complete publication");
            // Exercise the runtime request from the same UI event API used by BallField.
            Write(assets / "Scenes/InvalidScene.json", "{\"notAValidScene\":true}");
            Write(assets / "Scripts/SceneRequest.lua", R"(return {OnEvent=function(self,name)
if name ~= 'OnClick' then return end
local ok, message = Scene.Load('Scenes/DoesNotExist.json')
assert(not ok and type(message) == 'string')
ok, message = Scene.Load('../Outside.json')
assert(not ok and type(message) == 'string')
local position = self.entity:GetPosition()
local target = position.x == 0 and 'Scenes/InvalidScene.json' or 'Scenes/LuaDemo.json'
assert(Scene.Load(target))
assert(self.entity:IsValid())
assert(not Scene.Load('Scenes/LuaDemo.json'))
self.entity:SetPosition(Vec3(position.x+1,0,0))
end})");
            const auto requestEntity = Add(engine, "SceneRequest", "SceneRequest.lua");
            reg.emplace<UIButtonComponent>(requestEntity);
            frame();
            auto& runtime = engine.GetScripts().GetRuntime();
            const auto requestReference = runtime.Reference(requestEntity);
            const auto originalGeneration = engine.GetSceneGeneration();
            runtime.QueueUiClick(requestEntity);
            frame();
            Check(engine.IsSceneLoading() && runtime.Valid(requestReference) &&
                reg.get<TransformComponent>(requestEntity).position.x == 1, "Scene.Load destroyed its own Lua callback");
            const auto invalidDeadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
            while (engine.IsSceneLoading() && std::chrono::steady_clock::now() < invalidDeadline)
            {
                frame();
            }
            Check(!engine.IsSceneLoading() && !engine.GetSceneLoadProgress().error.empty() && engine.IsPlaying() &&
                engine.GetSceneGeneration() == originalGeneration && runtime.Valid(requestReference),
                "Invalid scene replaced the current Play world");
            runtime.QueueUiClick(requestEntity);
            frame();
            waitScene();
            Check(engine.GetSceneGeneration() == originalGeneration + 1 && !runtime.Valid(requestReference) && engine.IsPlaying() &&
                engine.GetScripts().GetStatus(Find(reg, "SpinnerSlow")) == "Running", "Deferred Lua scene switch failed");
            engine.EndPlay();
            // Stop while another asynchronous scene read/publication is active.
            Check(engine.LoadScene("Scenes/LuaDemo.json", error), "Async restore fixture rejected");
            Check(!engine.BeginPlay(error), "Play started on a partial scene");
            Check(engine.RestorePlaySnapshot("Scenes/EditorPlaySnapshot.json", error), "Stop could not queue restoration behind pending scene");
            waitScene(); Check(!engine.IsPlaying(), "Queued restore restarted scripts");
            {
                // Hot reload: the watcher runs as a JobSystem task, results apply on the main thread.
                auto& scripts = engine.GetScripts();
                const auto pumpFor = [&](std::chrono::milliseconds duration)
                {
                    const auto end = std::chrono::steady_clock::now() + duration;
                    while (std::chrono::steady_clock::now() < end) frame();
                };
                const auto pumpUntil = [&](const auto& condition, const char* message)
                {
                    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
                    while (!condition() && std::chrono::steady_clock::now() < deadline) frame();
                    Check(condition(), message);
                };
                Write(assets / "Scripts/Hot.lua", R"(return {parameters={step=1},
OnInit=function(self) self.n=0; self.entity:SetScale(Vec3(self.params.step,1,1)) end,
OnUpdate=function(self,dt) self.n=self.n+1; self.entity:SetPosition(Vec3(self.n,0,0)) end})");
                const auto hot = Add(engine, "Hot", "Hot.lua");
                reg.get<TransformComponent>(hot).rotation = glm::vec3(0.5f, 0, 0);
                Check(engine.BeginPlay(error), "Hot reload Play failed");
                pumpFor(std::chrono::milliseconds(700)); // The watcher records the file's first stamp.
                Check(reg.get<TransformComponent>(hot).position.x > 20, "Hot reload fixture did not run");
                const auto reloads = scripts.GetHotReloadCount();
                reg.get<TransformComponent>(hot).rotation = glm::vec3(2, 0, 0);
                Write(assets / "Scripts/Hot.lua", R"(return {parameters={step=3},
OnInit=function(self) self.n=0; self.entity:SetScale(Vec3(self.params.step,1,1)) end,
OnUpdate=function(self,dt) self.n=self.n+1; self.entity:SetPosition(Vec3(-self.n,0,0)) end})");
                pumpUntil([&] { return scripts.GetHotReloadCount() > reloads; }, "Edited script was not hot-reloaded in Play");
                frame();
                const auto& reset = reg.get<TransformComponent>(hot);
                Check(reset.scale.x == 3 && reset.position.x < 0 && reset.position.x > -5,
                    "Hot reload did not restart the instance with fresh state and new defaults");
                Check(reset.rotation == glm::vec3(0.5f, 0, 0), "Hot reload did not reset the object to its Play-start transform");
                Check(engine.IsPlaying() && scripts.GetStatus(hot) == "Running", "Hot reload stopped Play");
                (void)scripts.TakeHotReloadNotice();
                Write(assets / "Scripts/Hot.lua", "return { OnUpdate = this is not Lua }");
                std::string notice;
                pumpUntil([&] { if (notice.empty()) notice = scripts.TakeHotReloadNotice(); return !notice.empty(); },
                    "Broken script edit produced no hot reload notice");
                Check(notice.find("rejected") != std::string::npos && notice.find("Scripts/Hot.lua:1:") != std::string::npos,
                    "Rejected hot reload lacks file:line");
                const float before = reg.get<TransformComponent>(hot).position.x;
                frame(); frame();
                Check(scripts.GetError(hot).empty() && reg.get<TransformComponent>(hot).position.x < before,
                    "A rejected edit disturbed the running version");
                engine.EndPlay();
                Check(!scripts.Describe("Scripts/Hot.lua").error.empty(), "Broken script described without an error");
                Write(assets / "Scripts/Hot.lua", "return {parameters={step=5, label='edited'}}");
                pumpUntil([&] { const auto& d = scripts.Describe("Scripts/Hot.lua"); return d.error.empty() && d.defaults.contains("label"); },
                    "Edit-mode change did not refresh the inspector description");
                Check(std::get<double>(scripts.Describe("Scripts/Hot.lua").defaults.at("step")) == 5, "Refreshed defaults are wrong");
                scripts.DestroyEntity(hot);
                std::cout << "PASS: hot reload via JobSystem watcher, L1 reset in Play, rejected broken edit, Edit-mode refresh\n";
            }
#if defined(LSENGINE_WITH_NAVIGATION)
            Check(engine.LoadScene("Scenes/NavigationDemo.json", error), "Navigation demo request rejected");
            waitScene();
            auto& navigation = engine.GetNavigation();
            auto& navigationRegistry = engine.GetRegistry();
            const auto geometry = Navigation::CaptureGeometry(navigationRegistry, engine.GetResources());
            Check(geometry.diagnostics.selectedMeshes == 25 && geometry.diagnostics.capturedMeshes == 25,
                "Navigation demo did not capture its floor, original steps, and spiral staircase");
            Check(geometry.diagnostics.unavailableMeshes == 0 && !geometry.Empty(),
                "Navigation demo mesh data was unavailable");
            Check(navigation.BeginBake(navigationRegistry, engine.GetSceneGeneration()),
                "Navigation demo bake could not start");
            navigation.CancelBake();
            Check(navigation.BeginBake(navigationRegistry, engine.GetSceneGeneration()),
                "Navigation bake restart after cancellation failed");
            const auto bakeDeadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
            while (navigation.IsBakeActive() && std::chrono::steady_clock::now() < bakeDeadline)
            {
                std::this_thread::sleep_for(std::chrono::milliseconds(2));
                timer.Tick();
                FrameContext context{timer, input, 1.0f / 60};
                engine.Update(context);
            }
            Check(!navigation.IsBakeActive() && navigation.HasNavMesh() && navigation.GetLastError().empty(),
                "Navigation demo bake did not publish a mesh");
            navigation.GetDebugOptions().enabled = true;
            frame();
            Check(navigationRegistry.view<Navigation::NavMeshSourceComponent>().size() == 26,
                "Excluded navigation decoration was not preserved in ECS");

            const auto land = Find(navigationRegistry, "LandAgent");
            const auto water = Find(navigationRegistry, "WaterAgent");
            Check(land != entt::null && water != entt::null, "Navigation demo agents are missing");
            const auto& landTransform = navigationRegistry.get<TransformComponent>(land);
            const auto& waterTransform = navigationRegistry.get<TransformComponent>(water);
            const auto& landAgent = navigationRegistry.get<Navigation::NavAgentComponent>(land);
            const auto& waterAgent = navigationRegistry.get<Navigation::NavAgentComponent>(water);
            const glm::vec3 areaRouteStart(-12.0f, 0.4f, -1.5f);
            const glm::vec3 areaRouteGoal(12.0f, 0.0f, -1.5f);
            const glm::vec3 spiralGoal(-11.0f, 3.2f, 8.0f);
            const auto landPath = navigation.FindPath(areaRouteStart, areaRouteGoal, landAgent);
            const auto waterPath = navigation.FindPath(waterTransform.position, glm::vec3(12, 0, 1.5f), waterAgent);
            const auto spiralPath = navigation.FindPath(landTransform.position, spiralGoal, landAgent);
            Check(landPath.status == Navigation::PathStatus::Complete && waterPath.status == Navigation::PathStatus::Complete &&
                spiralPath.status == Navigation::PathStatus::Complete,
                "Navigation demo direct queries failed");
            Check(spiralPath.hasProjectedGoal && spiralPath.projectedGoal.y > 2.8f,
                "Spiral staircase goal did not project to its top step");
            Check(landPath.waypoints.size() > waterPath.waypoints.size(),
                "Area filter did not make the land agent avoid the water passage");
            const auto pathLength = [](const Navigation::PathResult& path)
            {
                float length = 0.0f;
                for (size_t index = 1; index < path.waypoints.size(); ++index)
                {
                    length += glm::length(path.waypoints[index] - path.waypoints[index - 1]);
                }
                return length;
            };
            Check(pathLength(landPath) > pathLength(waterPath) * 1.5f,
                "Water passage did not provide the shorter route");

            const auto assetFile = assets / "Assets/Navigation/NavigationDemo.lsnavmesh";
            fs::create_directories(assetFile.parent_path());
            Check(navigation.SaveAsset(assetFile, error), ("Navigation demo asset save failed: " + error).c_str());
            Write(assets / "Assets/Navigation/Broken.lsnavmesh", "broken navigation asset");
            Check(!navigation.LoadAsset(assets / "Assets/Navigation/Broken.lsnavmesh", error) && navigation.HasNavMesh(),
                "Failed navigation asset load replaced the active mesh");
            const auto preservedPath = navigation.FindPath(areaRouteStart, areaRouteGoal, landAgent);
            Check(preservedPath.status == Navigation::PathStatus::Complete &&
                preservedPath.waypoints.size() == landPath.waypoints.size(),
                "Failed navigation asset load changed path queries");

            navigation.SetQueryBudget(1);
            Check(engine.BeginPlay(error), "Navigation demo Play failed");
            frame();
            const auto* firstLandPath = navigation.GetPath(land);
            const auto* firstWaterPath = navigation.GetPath(water);
            Check(firstLandPath && firstWaterPath &&
                ((firstLandPath->status == Navigation::PathStatus::Pending &&
                firstWaterPath->status == Navigation::PathStatus::Complete) ||
                (firstLandPath->status == Navigation::PathStatus::Complete &&
                firstWaterPath->status == Navigation::PathStatus::Pending)),
                "Navigation query budget did not limit the first frame to one request");
            frame();
            navigation.SetQueryBudget(64);
            Check(engine.GetScripts().GetError(land).empty() && engine.GetScripts().GetError(water).empty(),
                "Navigation Lua bindings failed in the demo");
            const auto* queuedLandPath = navigation.GetPath(land);
            const auto* queuedWaterPath = navigation.GetPath(water);
            Check(queuedLandPath && queuedWaterPath &&
                queuedLandPath->status == Navigation::PathStatus::Complete &&
                queuedWaterPath->status == Navigation::PathStatus::Complete,
                "Lua SetDestination did not produce complete entity paths");
            const float landStartX = landTransform.position.x;
            const float waterStartX = waterTransform.position.x;
            for (int index = 0; index < 8; ++index)
            {
                frame();
            }
            Check(glm::distance(landTransform.position, glm::vec3(landStartX, 0.4f, -1.5f)) > 0.000001f &&
                glm::distance(waterTransform.position, glm::vec3(waterStartX, 0.4f, 1.5f)) > 0.000001f,
                "Navigation followers did not move after Lua requests");

            navigation.Cancel(land);
            const auto cancelledPosition = landTransform.position;
            Check(navigation.GetPath(land) && navigation.GetPath(land)->status == Navigation::PathStatus::Cancelled,
                "Navigation cancellation did not update the entity path");
            for (int index = 0; index < 3; ++index)
            {
                std::this_thread::sleep_for(std::chrono::milliseconds(5));
                timer.Tick();
                FrameContext context{timer, input, 1.0f / 60};
                navigation.Update(navigationRegistry, context);
            }
            Check(landTransform.position == cancelledPosition, "Cancelled navigation follower kept moving");
            Check(navigation.SetDestination(navigationRegistry, land, spiralGoal) != 0,
                "Navigation request after cancellation failed");
            navigationRegistry.emplace<RigidbodyComponent>(land);
            const auto dynamicBodyPosition = landTransform.position;
            timer.Tick();
            FrameContext resumedContext{timer, input, 1.0f / 60};
            navigation.Update(navigationRegistry, resumedContext);
            Check(landTransform.position == dynamicBodyPosition,
                "Navigation follower moved an entity with a dynamic rigidbody");
            navigationRegistry.remove<RigidbodyComponent>(land);

            const auto arrivalDeadline = std::chrono::steady_clock::now() + std::chrono::seconds(40);
            float maximumLandHeight = landTransform.position.y;
            float maximumSurfaceError = 0.0f;
            while ((navigationRegistry.get<Navigation::NavAgentComponent>(land).hasDestination ||
                navigationRegistry.get<Navigation::NavAgentComponent>(water).hasDestination) &&
                std::chrono::steady_clock::now() < arrivalDeadline)
            {
                std::this_thread::sleep_for(std::chrono::milliseconds(5));
                timer.Tick();
                FrameContext context{timer, input, 1.0f / 60};
                navigation.Update(navigationRegistry, context);
                maximumLandHeight = std::max(maximumLandHeight, landTransform.position.y);
                if (navigationRegistry.get<Navigation::NavAgentComponent>(land).hasDestination)
                {
                    const auto surface = navigation.FindNearestPoint(landTransform.position, landAgent);
                    if (surface)
                    {
                        const float groundOffset = navigationRegistry.get<Navigation::NavMeshFollowerComponent>(land).groundOffset;
                        maximumSurfaceError = std::max(maximumSurfaceError,
                            std::abs(landTransform.position.y - groundOffset - surface->y));
                    }
                }
            }
            Check(!navigationRegistry.get<Navigation::NavAgentComponent>(land).hasDestination &&
                !navigationRegistry.get<Navigation::NavAgentComponent>(water).hasDestination,
                "Navigation demo followers did not finish their routes");
            Check(maximumLandHeight > 3.4f && maximumSurfaceError < 0.2f,
                "Navigation follower cut through the spiral steps instead of following their height");
            Check(glm::distance(landTransform.position, glm::vec3(-11, 3.6f, 8)) < 0.35f &&
                glm::distance(waterTransform.position, glm::vec3(12, 0.4f, 1.5f)) < 0.3f,
                "Navigation demo followers stopped away from their goals");
            engine.EndPlay();

            Check(engine.LoadScene("Scenes/NavigationDemo.json", error), "Navigation demo asset reload rejected");
            waitScene();
            Check(navigation.HasNavMesh() && !navigation.IsBakeActive() && navigation.GetLastError().empty(),
                "Saved navigation asset was not loaded during scene startup");
            auto& reloadedRegistry = engine.GetRegistry();
            const auto reloadedLand = Find(reloadedRegistry, "LandAgent");
            const auto reloadedWater = Find(reloadedRegistry, "WaterAgent");
            const auto& reloadedLandTransform = reloadedRegistry.get<TransformComponent>(reloadedLand);
            const auto& reloadedWaterTransform = reloadedRegistry.get<TransformComponent>(reloadedWater);
            const auto reloadedLandPath = navigation.FindPath(reloadedLandTransform.position,
                spiralGoal, reloadedRegistry.get<Navigation::NavAgentComponent>(reloadedLand));
            const auto reloadedWaterPath = navigation.FindPath(reloadedWaterTransform.position,
                glm::vec3(12, 0, 1.5f), reloadedRegistry.get<Navigation::NavAgentComponent>(reloadedWater));
            Check(reloadedLandPath.status == Navigation::PathStatus::Complete &&
                reloadedWaterPath.status == Navigation::PathStatus::Complete &&
                reloadedLandPath.waypoints.size() == spiralPath.waypoints.size() &&
                reloadedWaterPath.waypoints.size() == waterPath.waypoints.size(),
                "Loaded navigation asset changed demo paths without a rebuild");
            Check(engine.BeginPlay(error), "Navigation demo Play after asset load failed");
            frame();
            Check(engine.GetScripts().GetError(reloadedLand).empty() && engine.GetScripts().GetError(reloadedWater).empty(),
                "Navigation Lua demo failed after asset load");
            engine.EndPlay();
            Check(navigation.SetDestination(reloadedRegistry, reloadedLand, spiralGoal) != 0 &&
                navigation.GetPath(reloadedLand)->status == Navigation::PathStatus::Pending,
                "Could not queue a navigation request before scene change");
            Check(engine.LoadScene("Scenes/LuaDemo.json", error), "Scene change with pending navigation failed");
            waitScene();
            Check(!navigation.HasNavMesh() && !navigation.IsBakeActive() && navigation.GetPath(reloadedLand) == nullptr,
                "Scene change retained stale navigation results or mesh data");
            Check(engine.LoadScene("Scenes/NavigationDemo.json", error), "Navigation demo final reload failed");
            waitScene();
            Check(navigation.HasNavMesh(), "Navigation asset did not reload after a non-navigation scene");
            Check(navigation.BeginBake(engine.GetRegistry(), engine.GetSceneGeneration()),
                "Navigation shutdown bake could not start");
            navigation.Shutdown();
            Check(!navigation.IsBakeActive(), "Navigation shutdown left an active bake");
            navigation.Shutdown();
            navigation.GetDebugOptions().enabled = false;
            std::cout << "PASS: navigation ECS capture, bake restart/cancel/shutdown, query budget, area filters, Lua API, dynamic-body guard, follower arrival, safe asset load and scene lifecycle\n";
#endif
            {
                Write(assets / "Scripts/PauseProbe.lua", R"(return {
OnInit = function(self) self.entity:SetScale(self.entity:GetScale() + Vec3(1,0,0)) end,
OnUpdate = function(self, dt)
    self.entity:SetPosition(self.entity:GetPosition() + Vec3(1,0,0))
end,
OnFixedUpdate = function(self, dt)
    self.entity:SetPosition(self.entity:GetPosition() + Vec3(0,1,0))
end
})");
                const auto probe = Add(engine, "PauseProbe", "PauseProbe.lua");
                const auto body = Add(engine, "PauseBody", "");
                auto& rigidbody = reg.emplace<RigidbodyComponent>(body);
                rigidbody.useGravity = false;
                rigidbody.velocity = glm::vec3(1, 0, 0);
                const auto camera = Add(engine, "PauseCamera", "");
                auto& cameraComponent = reg.emplace<CameraComponent>(camera);
                cameraComponent.fov = glm::half_pi<float>();
                cameraComponent.nearZ = 0.1f;
                cameraComponent.farZ = 100.0f;
                cameraComponent.aspectRatio = 1.0f;
                Check(!engine.ToggleScenePauseMenu(true), "Edit mode accepted modal pause");
                Check(engine.BeginPlay(error), "Pause fixture Play failed");
                frame(3);
                Check(!engine.ToggleScenePauseMenu(false), "Scene without menu was paused");
                const auto session = engine.GetScripts().GetRuntime().Reference(probe);
                const auto generation = engine.GetSceneGeneration();
                const auto probePosition = reg.get<TransformComponent>(probe).position;
                const auto bodyPosition = reg.get<TransformComponent>(body).position;
                const auto cameraTransform = reg.get<TransformComponent>(camera);
                Check(engine.ToggleScenePauseMenu(true) && engine.IsGameplayPaused() && engine.IsScenePauseMenuOpen(),
                    "SceneUI modal did not pause an active Play session");
                engine.SetGameUIModal(false);
                Check(engine.IsScenePauseMenuOpen(), "Legacy GameUI sync closed the SceneUI modal");
                // These probes detect even a single call to the animation or particle updater.
                const auto animationEntity = Add(engine, "PauseAnimationProbe", "");
                auto& animation = reg.emplace<AnimationComponent>(animationEntity);
                const auto particleEntity = Add(engine, "PauseParticleProbe", "");
                auto& particles = reg.emplace<ParticleEmitterComponent>(particleEntity);
                particles.autoplay = false;
                input.keys['W'] = true;
                input.mouseButtons[0] = true;
                input.mouseDeltaX = 25.0f;
                frame(3);
                frame(3);
                Check(reg.get<TransformComponent>(probe).position == probePosition &&
                    reg.get<TransformComponent>(body).position == bodyPosition &&
                    reg.get<TransformComponent>(camera).position == cameraTransform.position &&
                    reg.get<TransformComponent>(camera).rotation == cameraTransform.rotation &&
                    !animation.gameMode && !particles.observed, "A gameplay system advanced during the modal");
                input = {};
                Check(engine.ToggleScenePauseMenu(true) && !engine.IsGameplayPaused(), "Second toggle did not resume");
                frame(3);
                Check(reg.get<TransformComponent>(probe).position == probePosition + glm::vec3(1, 3, 0) &&
                    reg.get<TransformComponent>(probe).scale == glm::vec3(2, 1, 1) &&
                    reg.get<TransformComponent>(body).position.x > bodyPosition.x &&
                    animation.gameMode && particles.observed &&
                    engine.GetSceneGeneration() == generation && engine.GetScripts().GetRuntime().Valid(session),
                    "Resume did not continue the original simulation and Lua state");
                engine.SetGameUIModal(true);
                const auto legacyPosition = reg.get<TransformComponent>(probe).position;
                Check(engine.IsGameplayPaused() && !engine.IsScenePauseMenuOpen() && !engine.ToggleScenePauseMenu(true),
                    "Legacy modal did not retain priority");
                frame(3);
                Check(reg.get<TransformComponent>(probe).position == legacyPosition,
                    "Legacy GameUI did not use the shared pause gate");
                engine.SetGameUIModal(false);
                Check(engine.ToggleScenePauseMenu(true), "Could not reopen the SceneUI modal");
                engine.EndPlay();
                Check(!engine.IsGameplayPaused() && !engine.IsScenePauseMenuOpen(), "Stop retained modal state");
                Check(engine.BeginPlay(error) && engine.ToggleScenePauseMenu(true), "New Play session could not pause");
                Check(engine.LoadScene("Scenes/LuaDemo.json", error) && engine.IsGameplayPaused(),
                    "Scene loading prematurely reset the previous modal");
                waitScene();
                Check(engine.IsPlaying() && !engine.IsScenePauseMenuOpen(), "New scene inherited the previous modal");
                engine.EndPlay();
                std::cout << "PASS: shared GameUI/SceneUI modal, frozen Lua/physics/camera/animation/particles, resume and Stop\n";
            }
            {
                Write(assets / "Scripts/PauseInputProbe.lua", R"(return {
    OnUpdate = function(self, dt)
        self.entity:SetPosition(self.entity:GetPosition() + Vec3(1, 0, 0))
        if Input.IsKeyPressed(Key.P) then
            assert(Game.Pause() and Game.Pause() and Game.IsPaused())
        end
    end,
    OnFixedUpdate = function(self, dt)
        self.entity:SetPosition(self.entity:GetPosition() + Vec3(0, 1, 0))
    end,
    OnEvent = function(self, name)
        assert(name == "OnClick" and not Game.IsPaused())
        self.entity:SetPosition(self.entity:GetPosition() + Vec3(0, 0, 1))
    end
})");
                Write(assets / "Scripts/PauseController.lua", R"(return {
    OnInit = function(self)
        for _, name in ipairs({"Stay", "Resume", "Missing", "Invalid", "Load", "HUD"}) do
            UI.Subscribe(assert(UI.FindByName(name)))
        end
    end,
    OnUpdate = function(self, dt)
        self.entity:SetPosition(self.entity:GetPosition() + Vec3(0, 1, 0))
    end,
    OnFixedUpdate = function(self, dt)
        self.entity:SetPosition(self.entity:GetPosition() + Vec3(0, 0, 1))
    end,
    OnEvent = function(self, name, payload, sender)
        assert(name == "OnClick" and Game.IsPaused())
        assert(not Input.IsKeyDown(Key.W) and not Input.IsKeyPressed(Key.W))
        assert(Input.GetPointerState() == nil)
        assert(sender ~= UI.FindByName("HUD"))
        if sender == UI.FindByName("Stay") then
            assert(Game.Pause() and Game.Pause() and Game.IsPaused())
            Entity.FindByName("PauseInputProbe"):SendEvent("OnClick", {})
        elseif sender == UI.FindByName("Resume") then
            assert(Game.Resume() and Game.Resume() and not Game.IsPaused())
        elseif sender == UI.FindByName("Missing") then
            assert(not Scene.Load("Scenes/PauseMissing.json") and Game.IsPaused())
        elseif sender == UI.FindByName("Invalid") then
            assert(Scene.Load("Scenes/PauseInvalid.json") and Game.IsPaused())
        elseif sender == UI.FindByName("Load") then
            assert(Scene.Load("Scenes/PauseLoaded.json") and Game.IsPaused())
        end
        self.entity:SetPosition(self.entity:GetPosition() + Vec3(1, 0, 0))
    end,
    OnDestroy = function(self)
        assert(not Game.Quit())
        GameUI.Publish("pause-destroyed", "yes")
    end
})");
                Write(assets / "Scripts/PauseQuit.lua", R"(return {
    OnInit = function(self)
        assert(not Game.IsPaused())
    end,
    OnEvent = function(self, name)
        assert(name == "OnClick" and Game.IsPaused())
        assert(Game.Quit() and Game.Quit())
        self.entity:SetPosition(Vec3(1, 2, 3))
    end,
    OnDestroy = function(self)
        GameUI.Publish("pause-destroyed", "yes")
    end
})");
                Write(assets / "Scripts/PauseLoaded.lua", R"(return {
    OnInit = function(self)
        assert(not Game.IsPaused() and Game.Resume())
    end
})");
                Write(assets / "Scenes/PauseInvalid.json", "{ broken json");
                Write(assets / "Scenes/PauseLoaded.json", R"({"version":1,"entities":[
                    {"tag":"PauseLoaded","script":{"path":"Scripts/PauseLoaded.lua"}}
                ]})");
                const auto destroyed = std::make_shared<int>(0);
                auto& runtime = engine.GetScripts().GetRuntime();
                runtime.SetUiPublisher([destroyed](std::string_view key, std::string value)
                {
                    if (key == "pause-destroyed" && value == "yes")
                    {
                        ++*destroyed;
                    }
                });
                const auto addRoot = [&]
                {
                    const auto rootEntity = Add(engine, "PauseRoot", "");
                    auto& rootRect = reg.emplace<RectTransformComponent>(rootEntity);
                    rootRect.id = "pause-root";
                    rootRect.pauseMenu = true;
                    reg.emplace<CanvasComponent>(rootEntity);
                };
                const auto addButton = [&](const char* name, glm::vec2 position, bool modal, const char* script = "")
                {
                    const auto entity = Add(engine, name, script);
                    auto& rectangle = reg.emplace<RectTransformComponent>(entity);
                    rectangle.id = name;
                    rectangle.parent = modal ? "pause-root" : "";
                    rectangle.position = position;
                    rectangle.size = {90, 40};
                    reg.emplace<UIButtonComponent>(entity);
                    return entity;
                };
                addRoot();
                const auto stay = addButton("Stay", {-200, 0}, true);
                const auto resume = addButton("Resume", {-100, 0}, true);
                const auto missing = addButton("Missing", {0, 0}, true);
                const auto invalid = addButton("Invalid", {100, 0}, true);
                const auto load = addButton("Load", {200, 0}, true);
                const auto hud = addButton("HUD", {0, 150}, false);
                const auto probe = Add(engine, "PauseInputProbe", "PauseInputProbe.lua");
                const auto controller = Add(engine, "PauseController", "PauseController.lua");
                const glm::vec2 viewport(1280, 720);
                SceneUI::Pointer pointer;
                const auto center = [&](entt::entity entity)
                {
                    const auto layout = SceneUI::Layout(reg, viewport, SceneUI::LayoutMode::Paused);
                    const auto found = std::find_if(layout.begin(), layout.end(), [&](const SceneUI::Element& element)
                    {
                        return element.entity == entity;
                    });
                    Check(found != layout.end(), "Missing modal test element");
                    return found->Point(found->size * 0.5f);
                };
                const auto click = [&](entt::entity entity)
                {
                    const auto point = center(entity);
                    Check(pointer.Update(engine, viewport, point, false, false, false), "Modal did not block pointer");
                    Check(pointer.Update(engine, viewport, point, true, false, true), "Modal did not block press");
                    Check(pointer.Update(engine, viewport, point, false, true, false), "Modal did not block release");
                };
                Check(engine.BeginPlay(error), "Interactive pause Play failed");
                input.keysPressed['P'] = true;
                frame(0);
                Check(engine.IsScenePauseMenuOpen() && engine.GetScripts().GetError(probe).empty(),
                    "Game.Pause did not open the configured menu");
                const auto frozenProbe = reg.get<TransformComponent>(probe).position;
                const auto frozenController = reg.get<TransformComponent>(controller).position;
                const auto oldReference = runtime.Reference(controller);
                const auto oldGeneration = engine.GetSceneGeneration();
                const auto stayPoint = center(stay);
                pointer.Update(engine, viewport, stayPoint, false, false, false);
                Check(reg.get<UIButtonComponent>(stay).state == UIButtonState::Hover, "Pause hover state failed");
                pointer.Update(engine, viewport, stayPoint, true, false, true);
                Check(reg.get<UIButtonComponent>(stay).state == UIButtonState::Pressed, "Pause pressed state failed");
                pointer.Update(engine, viewport, stayPoint, false, true, false);
                click(hud);
                Check(reg.get<UIButtonComponent>(hud).state == UIButtonState::Normal, "HUD received modal hover");
                input.keys['W'] = true;
                input.keysPressed['W'] = true;
                frame(3);
                frame(3);
                Check(engine.GetScripts().GetError(controller).empty() && engine.GetScripts().GetError(probe).empty() &&
                    reg.get<TransformComponent>(controller).position == frozenController + glm::vec3(1, 0, 0) &&
                    reg.get<TransformComponent>(probe).position == frozenProbe,
                    "Pause click, input isolation or ordinary event deferral failed");
                click(resume);
                frame(3);
                Check(!engine.IsGameplayPaused() && reg.get<TransformComponent>(probe).position == frozenProbe &&
                    runtime.Valid(oldReference) && engine.GetSceneGeneration() == oldGeneration,
                    "Game.Resume ran gameplay in the click frame or replaced the scene");
                input = {};
                frame(3);
                Check(reg.get<TransformComponent>(probe).position == frozenProbe + glm::vec3(1, 3, 1),
                    "Resume lost the deferred ordinary event or restarted gameplay state");
                Check(engine.ToggleScenePauseMenu(SceneUI::HasPauseMenu(reg)), "Esc toggle did not open the menu");
                pointer.Update(engine, viewport, center(resume), true, false, true);
                Check(engine.ToggleScenePauseMenu(SceneUI::HasPauseMenu(reg)) && !engine.IsGameplayPaused(),
                    "Esc toggle did not close the menu");
                pointer.Update(engine, viewport, center(resume), false, true, false);
                Check(!pointer.Captured(), "Esc left a stale button capture");
                Check(engine.ToggleScenePauseMenu(SceneUI::HasPauseMenu(reg)), "Esc could not reopen the menu");
                click(missing);
                frame();
                Check(engine.IsGameplayPaused() && !engine.IsSceneLoading(), "Missing scene closed the pause menu");
                click(invalid);
                frame();
                Check(engine.IsGameplayPaused() && engine.IsSceneLoading(), "Loading interrupted modal state");
                const auto failureDeadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
                while (engine.IsSceneLoading() && std::chrono::steady_clock::now() < failureDeadline)
                {
                    frame();
                }
                Check(!engine.IsSceneLoading() && !engine.GetSceneLoadProgress().error.empty() &&
                    engine.IsScenePauseMenuOpen() && runtime.Valid(oldReference) &&
                    engine.GetSceneGeneration() == oldGeneration && *destroyed == 0,
                    "Failed scene request lost the paused world");
                click(load);
                frame();
                waitScene();
                const auto loaded = Find(reg, "PauseLoaded");
                Check(engine.IsPlaying() && !engine.IsGameplayPaused() && !runtime.Valid(oldReference) &&
                    engine.GetSceneGeneration() == oldGeneration + 1 && *destroyed == 1 &&
                    loaded != entt::null && engine.GetScripts().GetError(loaded).empty(),
                    "Successful modal scene switch did not tear down and resume correctly");
                addRoot();
                const auto quit = addButton("Quit", {0, 0}, true, "PauseQuit.lua");
                frame();
                Check(engine.ToggleScenePauseMenu(SceneUI::HasPauseMenu(reg)), "Quit menu could not open");
                click(quit);
                frame();
                Check(engine.IsQuitRequested() && engine.IsPlaying() &&
                    reg.get<TransformComponent>(quit).position == glm::vec3(1, 2, 3),
                    "Game.Quit destroyed its own callback instead of requesting a safe stop");
                engine.EndPlay();
                Check(!engine.IsPlaying() && !engine.IsGameplayPaused() && !engine.IsQuitRequested() && *destroyed == 2,
                    "Graceful quit did not finish script lifecycle");
                runtime.SetUiPublisher({});
                std::cout << "PASS: modal pointer, subscribed Lua click, idempotent pause/resume, event isolation, Esc, load failure/success and graceful quit\n";
            }
            engine.Shutdown(); renderer.FlushCommandQueue();
            std::cout << "PASS: private globals/locals, optional callbacks, fixed ordering/edges, pause/re-enable, copied/batched events, cleanup, prefab spawn/overrides/mesh reuse, stale handles, syntax/missing/runtime errors, instruction hooks, scene generations, async restoration\n";
        }
        DestroyWindow(window); UnregisterClassW(cls.lpszClassName, instance);
        return 0;
    }
    catch (const std::exception& error) { std::cerr << "FAIL: " << error.what() << std::endl; return 1; }
}
