// Try2.cpp : Этот файл содержит функцию "main". Здесь начинается и заканчивается выполнение программы.
//

#include <iostream>
#include <entt/entt.hpp>
#include "Application.h"
#include "CrashReporter.h"
#include "FrameBenchmark.h"
#include "ImGuiBridge.h"
#include "ScriptSystem.h"
#include "Editor/EditorContext.h"
#include "Editor/EditorSceneIO.h"
#include "AssetPaths.h"
#include "GameUI.h"
#include "Project.h"
#include "ImageIO.h"
#include "SceneSerializer.h"
#include "Editor/EditorPlayWindow.h"
#include "Editor/EditorProject.h"
#include <nlohmann/json.hpp>
#include <fstream>
#include <shellapi.h>
#include "../../tests/TerrainValidation.h"
#include "../../tests/EditorValidation.h"
#pragma comment(lib, "Shell32.lib")

#include <string>
#include <filesystem>
#include <stdexcept>
#include <iterator>

namespace
{
    void ConfigureRuntimeDirectory()
    {
        namespace fs = std::filesystem;
        const auto hasAssets = [](const fs::path& directory)
        {
            return fs::is_regular_file(directory / "Shaders/Default.hlsl") &&
                fs::is_directory(directory / "Scenes");
        };
        if (hasAssets(fs::current_path())) return;

        std::wstring executable(32768, L'\0');
        const DWORD length = GetModuleFileNameW(nullptr, executable.data(), static_cast<DWORD>(executable.size()));
        if (!length || length >= executable.size())
            throw std::runtime_error("Could not determine the executable directory");
        executable.resize(length);
        for (fs::path directory = fs::path(executable).parent_path(); !directory.empty();)
        {
            if (hasAssets(directory))
            {
                fs::current_path(directory);
                return;
            }
            const auto parent = directory.parent_path();
            if (parent == directory) break;
            directory = parent;
        }
        throw std::runtime_error("Could not find runtime assets: Shaders/Default.hlsl and Scenes near the executable");
    }
}

#pragma comment(lib, "d3dcompiler.lib")
#pragma comment(lib, "D3D12.lib")
#pragma comment(lib, "dxgi.lib")



class TestApp : public Application
{
public:
    TestApp(HINSTANCE hInstance, bool scriptSmoke = false, const std::string& gameScene = {},
        const std::wstring& title = L"LS Engine", bool gameSmoke = false, bool terrainSmoke = false);
    ~TestApp() override;
    void LoadGameUI(const std::filesystem::path& path, const std::string& manifestScene);
    LRESULT MsgProc(HWND window, UINT message, WPARAM key, LPARAM coordinates) override;
    /*TestApp(const TestApp& rhs) = delete;
    TestApp& operator=(const TestApp& rhs) = delete;
    ~TestApp();*/

    //virtual bool Initialize()override;
    // Editor "Play" process: the window title shows the scene once Play has started.
    void SetPlayWindow(const std::wstring& title, bool freeCamera)
    {
        mPlayTitle = title;
        mFreeCamera = freeCamera;
    }
    // End-to-end project check: "create" (new scene + PNG texture + save + reload + Play
    // window + Stop) or "reopen" (startup scene from the project file + Play + close window).
    void SetEditorStartupScene(const std::string& path)
    {
        mGameScene = path;
    }

    void SetEditorSmoke(bool preview, bool materialTest, bool renderStateTest)
    {
        mEditorValidation = std::make_unique<EditorValidation>();
        mEditorValidation->preview = preview;
        mEditorValidation->materialTest = materialTest;
        mEditorValidation->renderStateTest = renderStateTest;
    }
    void SetProjectSmoke(const std::string& mode) { mProjectSmoke = mode; }
    void EnableGameStartupSmoke()
    {
        mGameStartupSmoke = true;
    }

private:
    std::unique_ptr<GameUI> mGameUI;
    std::string mGameUIStartupScene;
    std::string mGameUIManifestScene;
    bool HasActiveGameUI() const;
    bool mScenePauseEscapeCaptured = false;
    bool HandleGameQuit();
    std::unique_ptr<EditorValidation> mEditorValidation;
    void AfterEditorUI() override
    {
        mEngine->SetGameUIModal(HasActiveGameUI() && mGameUI->IsModal());
        if (!mEditorValidation)
        {
            return;
        }
        try
        {
            mTimer.Start();
            mEditorValidation->Tick(*mEngine, *static_cast<D3DRenderAdapter*>(mRenderAdapter.get()));
        }
        catch (const std::exception& error)
        {
            std::cerr << "EDITOR_SMOKE_FAIL: " << error.what() << std::endl;
            mEditorValidation.reset();
            PostQuitMessage(2);
        }
    }
    void BeforeOverlay() override
    {
        if (HasActiveGameUI() && mEngine->IsScenePauseMenuOpen() && !mMinimized && !mResizing)
        {
            // SceneUI's modal must be above the legacy HUD, not covered by it.
            mGameUI->Draw(*mEngine, mClientWidth, mClientHeight);
        }
    }
    void AfterOverlay() override
    {
        if (HasActiveGameUI())
        {
            mGameUI->Tick(mEngine->GetScripts().IsHotReloadEnabled());
            mEngine->SetGameUIModal(mGameUI->IsModal());
        }
        if (HasActiveGameUI() && !mEngine->IsScenePauseMenuOpen() && !mMinimized && !mResizing)
        {
            mGameUI->Draw(*mEngine, mClientWidth, mClientHeight);
        }
        if (mEditorValidation)
        {
            mEditorValidation->AfterOverlay(*static_cast<D3DRenderAdapter*>(mRenderAdapter.get()));
        }
        if (mGameStartupSmoke && !mEngine->IsSceneLoading())
        {
            const auto& sceneError = mEngine->GetSceneLoadProgress().error;
            if (!sceneError.empty())
            {
                std::cerr << "GAME_STARTUP_SMOKE_FAIL: " << sceneError << std::endl;
                PostQuitMessage(EXIT_FAILURE);
            }
            else if (mEngine->IsPlaying())
            {
                std::cout << "GAME_STARTUP_SMOKE_PASS: " << mEngine->GetScenePath() << std::endl;
                PostQuitMessage(EXIT_SUCCESS);
            }
        }
    }
    std::wstring mPlayTitle;
    uint64_t mPlayTitleGeneration = 0;
    void UpdatePlayWindowTitle();
    std::string mProjectSmoke;
    int mProjectStage = 0, mProjectFrames = 0, mProjectTotalFrames = 0;
    size_t mProjectEntities = 0;
    void CheckProjectSmoke();
    std::unique_ptr<TerrainValidation> mTerrainValidation;
    void CheckScriptSmoke();
    void CheckGameSmoke();
    void CheckBallfieldUISmoke();
    int mUISmokeStage = 0;
    bool mGameSmoke = false;
    bool mGameStartupSmoke = false;
    int mGameSteps = 0;
    float mBallMaxX = 0;
    bool mGoalSeen = false, mKickoffSeen = false;
    size_t mConfettiMax = 0;
    float mConfettiSpread = 0;
    bool mConfettiCleared = false;
    InputState GameSmokeInput() const;
    bool mScriptSmoke = false;
    int mScriptSmokeStage = 0, mScriptSmokeFrames = 0, mScriptSmokeTotalFrames = 0;
    //virtual void Init()override;
    virtual void Update(const FrameContext& context)override;
    virtual void PhysicsUpdate(const FrameContext& context)override;
    virtual void Draw(const FrameContext& context)override;
};

TestApp::TestApp(HINSTANCE hInstance, bool scriptSmoke, const std::string& gameScene,
    const std::wstring& title, bool gameSmoke, bool terrainSmoke)
    : Application(hInstance), mScriptSmoke(scriptSmoke), mGameSmoke(gameSmoke)
{
    mGameScene = gameScene;
    mStandalone = !gameScene.empty() && !terrainSmoke;
    if(terrainSmoke)mTerrainValidation=std::make_unique<TerrainValidation>();
    mMainWndCaption = title;
    if (!mStandalone && !mTerrainValidation)
    {
        mClientWidth = 1440;
        mClientHeight = 900;
    }
    ImGuiBridge::SetRuntimeMode(mStandalone);
}


TestApp::~TestApp()
{
    if (mGameUI)
    {
        mEngine->GetScripts().GetRuntime().SetUiPublisher({});
        mEngine->GetScripts().GetRuntime().SetGameControls({}, {}, {});
    }
}

bool TestApp::HasActiveGameUI() const
{
    if (!mGameUI || !mEngine)
    {
        return false;
    }
    const auto& scene = mEngine->GetScenePath();
    return _stricmp(scene.c_str(), mGameUIStartupScene.c_str()) == 0 ||
        _stricmp(scene.c_str(), mGameUIManifestScene.c_str()) == 0;
}

void TestApp::LoadGameUI(const std::filesystem::path& path, const std::string& manifestScene)
{
    const auto& root = mEngine->GetAssetRoot();
    mGameUIStartupScene = AssetPaths::MakeProjectRelative(root, AssetPaths::ToUtf8(AssetPaths::Resolve(root, mGameScene)));
    mGameUIManifestScene = AssetPaths::MakeProjectRelative(root, AssetPaths::ToUtf8(AssetPaths::Resolve(root, manifestScene)));
    mGameUI = std::make_unique<GameUI>(path, *static_cast<D3DRenderAdapter*>(mRenderAdapter.get()));
    mEngine->GetScripts().GetRuntime().SetGameControls(
        [this] { return mEngine->IsGameplayPaused(); },
        [this](bool paused)
        {
            if (mEngine->SetScenePauseMenuOpen(paused, paused && SceneUI::HasPauseMenu(mEngine->GetRegistry())))
            {
                return true;
            }
            if (!HasActiveGameUI() || !mEngine->IsPlaying() ||
                mEngine->IsSceneLoading() || mEngine->IsQuitRequested() || mEngine->IsScenePauseMenuOpen())
            {
                return false;
            }
            if (!mGameUI->SetPaused(paused))
            {
                return false;
            }
            mEngine->SetGameUIModal(mGameUI->IsModal());
            return true;
        },
        [this] { return mEngine->RequestQuit(); });
    mEngine->GetScripts().GetRuntime().SetUiPublisher([this](std::string_view key, std::string value)
    {
        if (HasActiveGameUI())
        {
            mGameUI->Publish(key, std::move(value));
        }
    });
}

LRESULT TestApp::MsgProc(HWND window, UINT message, WPARAM key, LPARAM coordinates)
{
    if (mEngine)
    {
        mEngine->SetGameUIModal(HasActiveGameUI() && mGameUI->IsModal());
        SynchronizeGameplayInput();
        if (message == WM_LBUTTONDOWN)
        {
            mSuppressLeftRelease = false;
        }
        else if (message == WM_LBUTTONUP && mSuppressLeftRelease)
        {
            mSuppressLeftRelease = false;
            if (ImGuiBridge::IsVisible())
            {
                ImGuiBridge::WndProcHandler(window, message, key, coordinates);
            }
            return 0;
        }
        if (message == WM_KILLFOCUS)
        {
            mScenePauseEscapeCaptured = false;
        }
        if (key == VK_SPACE && (message == WM_KEYDOWN || message == WM_KEYUP) && mEngine->IsPlaying() &&
            !ImGuiBridge::IsVisible() && SceneUI::IndexRectIds(mEngine->GetRegistry()).contains("HUD.TacticalPause"))
        {
            if (message == WM_KEYDOWN && !(coordinates & 0x40000000) && mEngine->ToggleTacticalPause())
            {
                SynchronizeGameplayInput();
            }
            return 0;
        }
        if (key == VK_ESCAPE && mScenePauseEscapeCaptured)
        {
            if (message == WM_KEYUP)
            {
                mScenePauseEscapeCaptured = false;
                return 0;
            }
            if (message == WM_KEYDOWN && (coordinates & 0x40000000))
            {
                return 0;
            }
        }
        if (message == WM_KEYUP && key == VK_ESCAPE && mEngine->IsPlaying() &&
            (mEngine->IsScenePauseMenuOpen() || SceneUI::HasPauseMenu(mEngine->GetRegistry())))
        {
            // Focus loss may have cleared the capture flag before the key was released.
            return 0;
        }
        if (message == WM_KEYDOWN && key == VK_ESCAPE && !(coordinates & 0x40000000) &&
            mEngine->IsPlaying() && !mEngine->IsSceneLoading() &&
            mEngine->ToggleScenePauseMenu(mEngine->IsScenePauseMenuOpen() || SceneUI::HasPauseMenu(mEngine->GetRegistry())))
        {
            mScenePauseEscapeCaptured = true;
            SynchronizeGameplayInput();
            return 0;
        }
        const bool loadingGame = mEngine->IsPlaying() && mEngine->IsSceneLoading();
        if ((mEngine->IsScenePauseMenuOpen() || mEngine->IsTacticallyPaused() ||
            loadingGame || mEngine->IsQuitRequested()) &&
            ((message >= WM_KEYFIRST && message <= WM_KEYLAST) ||
             (message >= WM_MOUSEFIRST && message <= WM_MOUSELAST)))
        {
            // The in-process editor may still use its own widgets (e.g. Stop).
            if (ImGuiBridge::IsVisible())
            {
                ImGuiBridge::WndProcHandler(window, message, key, coordinates);
            }
            else if (mEngine->IsScenePauseMenuOpen() && !loadingGame && !mEngine->IsQuitRequested())
            {
                RouteSceneUI(window, message, coordinates);
            }
            return 0;
        }
    }
    if (mSceneUIPointer.Captured() && RouteSceneUI(window, message, coordinates))
    {
        return 0;
    }
    if (HasActiveGameUI() && !mEngine->IsSceneLoading() && mGameUI->RouteInput(window, message, key, coordinates, mInput))
    {
        mEngine->SetGameUIModal(mGameUI->IsModal());
        SynchronizeGameplayInput();
        return 0;
    }
    if (RouteSceneUI(window, message, coordinates))
    {
        return 0;
    }
    return Application::MsgProc(window, message, key, coordinates);
}

// Blue (WASD) dribbles straight into the east goal while red (arrows) steps out of the way.
InputState TestApp::GameSmokeInput() const
{
    InputState input;
    input.keys[mGameSteps < 240 ? 'D' : mGameSteps < 420 ? 'W' : mGameSteps < 660 ? 'A' : 'S'] = true;
    if (mGameSteps < 240) input.keys[VK_UP] = true;
    return input;
}

void TestApp::PhysicsUpdate(const FrameContext& context)
{
	ZoneScopedN("PhysicsUpdate");
    if (mEngine->IsGameplayPaused())
    {
        return;
    }
    if (mGameSmoke && mEngine->IsPlaying())
    {
        auto scripted = context;
        scripted.input = GameSmokeInput();
        ++mGameSteps;
        mEngine->PhysicsUpdate(scripted);
    }
    else mEngine->PhysicsUpdate(context);
}
bool TestApp::HandleGameQuit()
{
    if (!mEngine->IsQuitRequested())
    {
        return false;
    }
    // Called after the engine update returns: no Lua callback is on the stack.
    if (mStandalone)
    {
        PostQuitMessage(0);
    }
    else
    {
        auto* editor = Editor_GetContext();
        if (editor && editor->engine == mEngine.get() && editor->mode == EditorMode::Play)
        {
            EditorSceneIO::EndPlay(*editor);
        }
        else
        {
            std::string error;
            mEngine->SetAnimationDemoSimulation(false, error);
            mEngine->EndPlay();
        }
    }
    SynchronizeGameplayInput();
    return true;
}

void TestApp::Update(const FrameContext& context)
{
	ZoneScopedN("Update");
    if (mEngine->IsGameplayPaused())
    {
        mEngine->Update(context);
        HandleGameQuit();
        return;
    }
    if (mScriptSmoke || mGameSmoke || mTerrainValidation) mTimer.Start(); // Hidden validation still needs a ticking clock.
    if (mGameSmoke)
    {
        auto scripted = context;
        scripted.input = GameSmokeInput();
        mEngine->Update(scripted);
    }
    else mEngine->Update(context);
    if (HandleGameQuit() || mEngine->IsGameplayPaused())
    {
        return;
    }
    if (mScriptSmoke) CheckScriptSmoke();
    if (mGameSmoke) CheckGameSmoke();
    if (!mPlayTitle.empty()) UpdatePlayWindowTitle();
    if (!mProjectSmoke.empty()) CheckProjectSmoke();
    if(mTerrainValidation)
    {
        try
        {
            if(mTerrainValidation->Tick(*mEngine,context,*static_cast<D3DRenderAdapter*>(mRenderAdapter.get())))
            {mTerrainValidation.reset();PostQuitMessage(0);}
        }
        catch(const std::exception& e){std::cerr<<"TERRAIN_SMOKE_FAIL: "<<e.what()<<std::endl;mTerrainValidation.reset();PostQuitMessage(2);}
    }
    if (mStandalone && !HasActiveGameUI() && context.input.keysPressed[VK_ESCAPE])
    {
        PostQuitMessage(0);
    }
}
void TestApp::Draw(const FrameContext& context)
{
	ZoneScopedN("Draw");
    if (HasActiveGameUI() && !mEngine->IsSceneLoading() && !mEngine->IsScenePauseMenuOpen())
    {
        mGameUI->ApplyCamera(*mEngine);
    }
	FrameBenchmark& benchmark = FrameBenchmark::Instance();
	benchmark.SetSceneReady(!mEngine->IsSceneLoading() && !mEngine->GetResources().HasPendingLoads());
	benchmark.BeginDraw();
	mEngine->Draw(context);
	benchmark.EndDraw();
    if(mTerrainValidation)mTerrainValidation->AfterDraw(*static_cast<D3DRenderAdapter*>(mRenderAdapter.get()));
}



// Opt-in integration check through the ordinary Application, renderer, editor
// Play/Stop handlers and frame loop. No replacement system or desktop input.
void TestApp::CheckScriptSmoke()
{
    try
    {
        if (++mScriptSmokeTotalFrames > 10000) throw std::runtime_error("Lua application smoke timed out");
        if (mEngine->IsSceneLoading()) return;
        if (!mEngine->GetSceneLoadProgress().error.empty()) throw std::runtime_error(mEngine->GetSceneLoadProgress().error);
        const auto find = [&](const char* name)
        {
            for (auto entity : mEngine->GetRegistry().view<TagComponent>())
                if (mEngine->GetRegistry().get<TagComponent>(entity).tag == name) return entity;
            throw std::runtime_error(std::string("Missing Lua demo entity: ") + name);
        };
        const auto check = [](bool valid, const char* error) { if (!valid) throw std::runtime_error(error); };
        auto* editor = Editor_GetContext();
        check(editor && editor->engine == mEngine.get(), "Editor is not connected to the actual application engine");
        if (mScriptSmokeStage == 0)
        {
            std::string error;
            check(mEngine->LoadScene(EditorSceneIO::LuaDemoPath(), error), "Could not open Lua demo");
            mScriptSmokeStage = 1;
            return;
        }
        const auto slow = find("SpinnerSlow"), fast = find("SpinnerFast");
        const auto& a = mEngine->GetRegistry().get<TransformComponent>(slow);
        const auto& b = mEngine->GetRegistry().get<TransformComponent>(fast);
        if (mScriptSmokeStage == 1 || mScriptSmokeStage == 3)
        {
            check(a.rotation == glm::vec3(0) && b.rotation == glm::vec3(0), "Edit/restored scene was changed by callbacks");
            EditorSceneIO::BeginPlay(*editor);
            check(mEngine->IsPlaying() && editor->mode == EditorMode::Play, "Actual editor Play failed");
            auto& registry = mEngine->GetRegistry();
            const auto pauseRoot = registry.create();
            auto& pauseRect = registry.emplace<RectTransformComponent>(pauseRoot);
            pauseRect.pauseMenu = true;
            const auto sceneGeneration = mEngine->GetSceneGeneration();
            MsgProc(mhMainWnd, WM_KEYDOWN, VK_ESCAPE, 0);
            check(mEngine->IsScenePauseMenuOpen(), "Esc did not open the modal");
            MsgProc(mhMainWnd, WM_KEYDOWN, VK_ESCAPE, 0x40000000);
            check(mEngine->IsScenePauseMenuOpen(), "Esc auto-repeat closed the modal");
            MsgProc(mhMainWnd, WM_KEYUP, VK_ESCAPE, 0);
            MsgProc(mhMainWnd, WM_KEYDOWN, VK_ESCAPE, 0);
            MsgProc(mhMainWnd, WM_KEYUP, VK_ESCAPE, 0);
            check(!mEngine->IsGameplayPaused() && mEngine->GetSceneGeneration() == sceneGeneration,
                "Second Esc did not resume the same scene");
            registry.destroy(pauseRoot);
            ++mScriptSmokeStage;
            mScriptSmokeFrames = 0;
        }
        else if (mScriptSmokeStage == 2 || mScriptSmokeStage == 4)
        {
            check(mEngine->GetScripts().GetError(slow).empty() && mEngine->GetScripts().GetError(fast).empty(), "Demo script failed");
            if (++mScriptSmokeFrames < 120) return;
            check(a.rotation.y > 0 && a.rotation.x == 0 && b.rotation.x < 0 && b.rotation.y == 0,
                "Application did not run independent spinner instances");
            if (mScriptSmokeStage == 4)
            {
                check(mEngine->RequestQuit() && HandleGameQuit(), "Game.Quit request did not reach the editor");
            }
            else
            {
                EditorSceneIO::EndPlay(*editor);
            }
            check(!mEngine->IsPlaying() && editor->mode == EditorMode::Edit, "Actual editor Stop failed");
            mScriptSmokeStage = mScriptSmokeStage == 2 ? 3 : 5;
        }
        else if (mScriptSmokeStage == 5)
        {
            check(a.rotation == glm::vec3(0) && b.rotation == glm::vec3(0), "Second Stop did not restore the snapshot");
            std::cout << "APP_LUA_SMOKE_PASS: actual Application + D3D12 + editor + Lua demo + Esc + Play/Stop/Play/Quit" << std::endl;
            mScriptSmoke = false;
            PostQuitMessage(0);
        }
    }
    catch (const std::exception& error)
    {
        std::cerr << "APP_LUA_SMOKE_FAIL: " << error.what() << std::endl;
        mScriptSmoke = false;
        PostQuitMessage(2);
    }
}

void TestApp::UpdatePlayWindowTitle()
{
    const auto generation = mEngine->GetSceneGeneration();
    if (mPlayTitleGeneration == generation)
    {
        return;
    }
    const auto& progress = mEngine->GetSceneLoadProgress();
    if (!progress.error.empty())
    {
        SetWindowTextW(mhMainWnd, (mPlayTitle + L" (error: " + AssetPaths::FromUtf8(progress.error).wstring() + L")").c_str());
        mPlayTitleGeneration = generation;
    }
    else if (mEngine->IsPlaying())
    {
        const auto controls = HasActiveGameUI() || SceneUI::HasPauseMenu(mEngine->GetRegistry()) ?
            L" | Esc pauses" : L" | Esc closes";
        const auto title = AssetPaths::FromUtf8(mEngine->GetProject().name).wstring() + L" | Play: " +
            AssetPaths::FromUtf8(mEngine->GetScenePath()).stem().wstring();
        SetWindowTextW(mhMainWnd, (title + controls).c_str());
        mPlayTitleGeneration = generation;
    }
}

void TestApp::CheckProjectSmoke()
{
    namespace fs = std::filesystem;
    try
    {
        if (++mProjectTotalFrames > 20000) throw std::runtime_error("Project smoke timed out at stage " + std::to_string(mProjectStage));
        const auto check = [](bool valid, const std::string& error) { if (!valid) throw std::runtime_error(error); };
        auto* editor = Editor_GetContext();
        check(editor && editor->engine == mEngine.get(), "Editor is not connected to the engine");
        EditorPlayWindow::Update(*editor); // The editor UI does this every frame.
        if (mEngine->IsSceneLoading()) return;
        check(mEngine->GetSceneLoadProgress().error.empty(), "Scene load failed: " + mEngine->GetSceneLoadProgress().error);
        auto& reg = mEngine->GetRegistry();
        const auto& root = mEngine->GetAssetRoot();
        const auto find = [&](const char* name)
        {
            for (auto entity : reg.view<TagComponent>())
                if (reg.get<TagComponent>(entity).tag == name) return entity;
            throw std::runtime_error(std::string("Missing entity: ") + name);
        };
        const std::string textured = "Scenes/Textured.json", texture = "Assets/Textures/external-checker.png";
        const auto texturesReady = [&]
        {
            const auto progress = mEngine->GetResources().GetTextureProgress();
            check(progress.failed == 0, "A texture failed to load");
            return progress.total > 0 && progress.ready == progress.total;
        };
        const auto checkTexturedGround = [&]
        {
            const auto& source = reg.get<MeshSourceComponent>(find("Ground"));
            check(source.mesh.material && AssetPaths::ToUtf8(source.mesh.material->albedoTexture) == texture,
                "Ground lost its project-relative PNG texture");
        };
        const auto gameWindowPlaying = [&]
        {
            const auto title = EditorPlayWindow::WindowTitle();
            check(title.find(L"(error") == std::wstring::npos, "Play window reported an error: " + AssetPaths::ToUtf8(title));
            return title.find(L"Play: Textured") != std::wstring::npos && title.find(L"Esc closes") != std::wstring::npos;
        };

        if (mProjectSmoke == "create")
        {
            switch (mProjectStage)
            {
            case 0: // New project: starter scene from the project file.
                check(mEngine->GetScenePath() == Project::DefaultScene, "Startup scene is not " + std::string(Project::DefaultScene));
                find("Camera"); find("Sun"); find("Ground");
                for (const char* folder : Project::Folders) check(fs::is_directory(root / folder), std::string("Missing folder ") + folder);
                Project::WriteStarterScene(root / AssetPaths::FromUtf8(textured)); // File > New Scene
                EditorSceneIO::LoadScene(*editor, textured.c_str());
                mProjectStage = 1;
                return;
            case 1:
            {
                check(mEngine->GetScenePath() == textured, "New scene was not opened");
                // A PNG outside the project is imported into Assets/Textures (Inspector > Browse).
                std::vector<uint8_t> pixels(64 * 64 * 4);
                for (uint32_t y = 0; y < 64; ++y) for (uint32_t x = 0; x < 64; ++x)
                {
                    const bool dark = ((x / 8) + (y / 8)) % 2;
                    uint8_t* p = &pixels[(size_t(y) * 64 + x) * 4];
                    p[0] = dark ? 40 : 230; p[1] = dark ? 90 : 200; p[2] = dark ? 160 : 60; p[3] = 255;
                }
                const auto external = root.parent_path() / L"external-checker.png";
                ImageIO::Save(external, ImageIO::FromRgba8(64, 64, std::move(pixels)));
                const auto imported = EditorProject::ImportTexture(*editor, external);
                check(imported == texture, "Unexpected imported texture path: " + imported);
                fs::remove(external);
                const auto ground = find("Ground");
                auto material = *reg.get<MeshSourceComponent>(ground).mesh.material;
                material.albedoTexture = AssetPaths::FromUtf8(imported).wstring();
                check(EditorProject::ApplyMaterial(*editor, ground, material), "Material was not applied: " + editor->statusMessage);
                EditorSceneIO::SaveCurrentScene(*editor);
                check(editor->statusMessage.rfind("Saved", 0) == 0, "Save failed: " + editor->statusMessage);
                EditorProject::SetCurrentSceneAsStartup(*editor);
                check(Project::Open(mEngine->GetProject().file).startupScene == textured, "Startup scene was not stored");
                std::ifstream saved(root / AssetPaths::FromUtf8(textured));
                const std::string json((std::istreambuf_iterator<char>(saved)), {});
                check(json.find("\"albedo\": \"" + texture + "\"") != std::string::npos, "Scene does not store the relative texture path");
                check(json.find(AssetPaths::ToUtf8(root)) == std::string::npos, "Scene contains an absolute project path");
                EditorSceneIO::LoadScene(*editor, textured.c_str()); // Read back from disk.
                mProjectStage = 2;
                mProjectFrames = 0;
                return;
            }
            case 2:
                checkTexturedGround();
                if (!texturesReady()) return;
                mProjectEntities = reg.view<TagComponent>().size();
                check(EditorPlayWindow::Start(*editor), "Play window: " + editor->statusMessage);
                mProjectStage = 3;
                mProjectFrames = 0;
                return;
            case 3:
                check(EditorPlayWindow::IsRunning(), "Play window exited early: " + editor->statusMessage);
                check(editor->mode == EditorMode::Edit && !mEngine->IsPlaying(), "Editor left Edit mode");
                if (!gameWindowPlaying()) return;
                if (++mProjectFrames < 60) return; // The game runs while the editor keeps rendering.
                EditorPlayWindow::Stop(*editor);
                mProjectStage = 4;
                return;
            case 4:
                if (EditorPlayWindow::IsRunning()) return;
                check(editor->statusMessage.find("Play stopped") != std::string::npos, "Unexpected stop status: " + editor->statusMessage);
                check(editor->mode == EditorMode::Edit && !mEngine->IsPlaying(), "Editor is not in Edit mode after Stop");
                checkTexturedGround();
                check(reg.view<TagComponent>().size() == mProjectEntities, "Editor scene changed during Play");
                std::cout << "PROJECT_SMOKE_PASS: create; project " << AssetPaths::ToUtf8(mEngine->GetProject().file)
                    << ", new scene with imported PNG, relative save, reload, Play window, Stop" << std::endl;
                mProjectSmoke.clear();
                PostQuitMessage(0);
                return;
            }
        }
        else if (mProjectSmoke == "reopen")
        {
            switch (mProjectStage)
            {
            case 0:
                check(mEngine->GetScenePath() == textured, "Reopened project did not start with " + textured);
                checkTexturedGround();
                if (!texturesReady()) return;
                check(EditorPlayWindow::Start(*editor), "Play window: " + editor->statusMessage);
                mProjectStage = 1;
                return;
            case 1:
                check(EditorPlayWindow::IsRunning(), "Play window exited early: " + editor->statusMessage);
                if (!gameWindowPlaying()) return;
                {
                    // The user closes the game window instead of pressing Stop.
                    std::wstring title = EditorPlayWindow::WindowTitle();
                    HWND game = FindWindowW(L"MainWnd", title.c_str());
                    check(game != nullptr, "Game window not found");
                    PostMessageW(game, WM_CLOSE, 0, 0);
                }
                mProjectStage = 2;
                return;
            case 2:
                if (EditorPlayWindow::IsRunning()) return;
                check(editor->mode == EditorMode::Edit && !mEngine->IsPlaying(), "Editor is not in Edit mode after the game closed");
                checkTexturedGround();
                std::cout << "PROJECT_SMOKE_PASS: reopen; startup scene and PNG from the project file, Play window closed by the user" << std::endl;
                mProjectSmoke.clear();
                PostQuitMessage(0);
                return;
            }
        }
        else throw std::runtime_error("Unknown project smoke mode " + mProjectSmoke);
    }
    catch (const std::exception& error)
    {
        std::cerr << "PROJECT_SMOKE_FAIL: " << error.what() << std::endl;
        mProjectSmoke.clear();
        EditorPlayWindow::Shutdown();
        PostQuitMessage(2);
    }
}

void TestApp::CheckBallfieldUISmoke()
{
    auto& registry = mEngine->GetRegistry();
    const auto find = [&](std::string_view id) -> entt::entity
    {
        for (const auto entity : registry.view<RectTransformComponent>())
        {
            if (registry.get<RectTransformComponent>(entity).id == id)
            {
                return entity;
            }
        }
        return entt::null;
    };
    const auto buttonEntity = find("ballfield-ui-button");
    const auto imageEntity = find("ballfield-ui-image");
    const auto labelEntity = find("ballfield-ui-label");
    if (buttonEntity == entt::null || imageEntity == entt::null || labelEntity == entt::null)
    {
        throw std::runtime_error("Ballfield UI probe is missing");
    }
    const auto require = [](bool condition, const char* message)
    {
        if (!condition)
        {
            throw std::runtime_error(message);
        }
    };
    auto& button = registry.get<UIButtonComponent>(buttonEntity);
    auto& imageRect = registry.get<RectTransformComponent>(imageEntity);
    if (mUISmokeStage == 0)
    {
        const auto texture = registry.get<UIImageComponent>(imageEntity).visual.texture;
        const auto imageData = ImageIO::Load(mEngine->GetResources().ResolveTextureAsset(texture));
        require(imageData.pixels[3] == 0 && imageData.pixels[(imageData.width * 20 + 20) * 4 + 3] > 0,
            "Ballfield texture does not contain alpha");
        for (const glm::vec2 viewport : {glm::vec2(800, 600), glm::vec2(1920, 1080), glm::vec2(2560, 1080)})
        {
            const auto layout = SceneUI::Layout(registry, viewport);
            const auto element = std::find_if(layout.begin(), layout.end(), [&](const SceneUI::Element& item)
            {
                return item.entity == buttonEntity;
            });
            require(element != layout.end(), "Button missing from UI layout");
            const auto center = element->Point(element->size * 0.5f);
            require(center.x > viewport.x / 2 && center.x < viewport.x && center.y > viewport.y / 2 && center.y < viewport.y,
                "UI anchors failed after resizing");
            require(SceneUI::HitTest(registry, layout, center) == buttonEntity, "UI hit test disagrees with layout");
        }
        const glm::vec2 viewport(1280, 720);
        const auto buttonCenter = [&]()
        {
            const auto layout = SceneUI::Layout(registry, viewport);
            for (const auto& element : layout)
            {
                if (element.entity == buttonEntity)
                {
                    return element.Point(element.size * 0.5f);
                }
            }
            throw std::runtime_error("Button missing from layout");
        };
        const auto center = buttonCenter();
        imageRect.rotation = 23;
        imageRect.scale = {0.8f, 0.9f};
        require(buttonCenter() != center && SceneUI::HitTest(registry, SceneUI::Layout(registry, viewport), buttonCenter()) == buttonEntity,
            "Child UI transformation or rotated hit test failed");
        imageRect.rotation = 0;
        imageRect.scale = {1, 1};
        imageRect.visible = false;
        require(SceneUI::HitTest(registry, SceneUI::Layout(registry, viewport), center) == entt::null, "Hidden parent received UI input");
        imageRect.visible = true;
        const auto blocker = registry.create();
        auto& blockerRect = registry.emplace<RectTransformComponent>(blocker, registry.get<RectTransformComponent>(buttonEntity));
        blockerRect.id = "ballfield-ui-smoke-blocker";
        blockerRect.order = 2;
        registry.emplace<UIButtonComponent>(blocker);
        registry.get<UIButtonComponent>(blocker).states[0].color.a = 0;
        require(SceneUI::HitTest(registry, SceneUI::Layout(registry, viewport), center) == blocker,
            "Topmost transparent button did not block lower button");
        registry.destroy(blocker);
        SceneUI::Pointer pointer;
        require(pointer.Update(*mEngine, viewport, center, false, false, false) && button.state == UIButtonState::Hover,
            "UI hover did not capture input");
        require(pointer.Update(*mEngine, viewport, center, true, false, true) && button.state == UIButtonState::Pressed,
            "UI press failed");
        require(pointer.Update(*mEngine, viewport, {0, 0}, false, true, false) && button.state == UIButtonState::Normal,
            "UI release outside failed to consume captured input");
        button.interactable = false;
        pointer.Update(*mEngine, viewport, center, true, false, true);
        require(button.state == UIButtonState::Disabled, "Disabled UI state failed");
        pointer.Update(*mEngine, viewport, center, false, true, false);
        button.interactable = true;
        pointer.Update(*mEngine, viewport, center, true, false, true);
        pointer.Update(*mEngine, viewport, center, false, true, false);

        const auto temporary = std::filesystem::temp_directory_path() / ("LSEngine-UI-" + ProjectAssets::NewUID());
        std::filesystem::create_directories(temporary);
        const auto scene = temporary / "BallField.json";
        const auto prefab = temporary / "Button.json";
        std::string error;
        require(mEngine->SaveScene(AssetPaths::ToUtf8(scene), error), "Could not save Ballfield UI round trip");
        SceneSerializer::SavePrefab(registry, buttonEntity, prefab, mEngine->GetAssetRoot());
        const auto description = SceneSerializer::ReadPrefab(prefab, "Button");
        require(description.uiButton && description.rectTransform && description.uiText &&
            description.uiButton->states[2].texture == button.states[2].texture, "UI prefab round trip failed");
        const auto liveLayoutSize = SceneUI::Layout(registry, viewport).size();
        World restored;
        for (const auto& item : SceneSerializer::Read(AssetPaths::ToUtf8(scene)).entities)
        {
            if (item.rectTransform)
            {
                SceneSerializer::CreateEntity(restored, mEngine->GetResources(), item);
            }
        }
        require(SceneUI::Layout(restored.registry, viewport).size() == liveLayoutSize,
            "Saved Ballfield UI hierarchy did not reload");
        std::filesystem::remove(prefab);
        std::filesystem::remove(scene);
        std::filesystem::remove(temporary);
        mUISmokeStage = 1;
    }
    else if (mUISmokeStage == 1)
    {
        require(registry.get<UITextComponent>(labelEntity).text == "Нажатий: 1", "UI OnClick was missing or duplicated");
        mUISmokeStage = 2;
    }
    if (mUISmokeStage == 2)
    {
        bool ready = true;
        for (const auto& visual : button.states)
        {
            const auto texture = mEngine->GetResources().LoadTexture(AssetPaths::FromUtf8(visual.texture).wstring());
            ready &= mEngine->GetRenderer().TexturePreview(texture) != 0;
        }
        if (ready && mEngine->GetRenderer().ProjectScenePoint({0, 0, 0}))
        {
            std::cout << "UI_SMOKE_PASS: alpha, resizing, hierarchy, overlap, button states, Lua OnClick, scene/prefab round trip, texture SRVs, projection" << std::endl;
            mUISmokeStage = 3;
        }
    }
}

void TestApp::CheckGameSmoke()
{
    try
    {
        if (!mEngine->GetSceneLoadProgress().error.empty()) throw std::runtime_error(mEngine->GetSceneLoadProgress().error);
        if (!mEngine->IsPlaying()) return;
        if (mUISmokeStage != 3)
        {
            CheckBallfieldUISmoke();
        }
        if (ImGuiBridge::IsVisible() || ImGuiBridge::IsLicensed()) throw std::runtime_error("Editor enabled in game mode");
        auto& reg = mEngine->GetRegistry();
        size_t confetti = 0;
        glm::vec3 firstConfetti{};
        for (auto entity : reg.view<TagComponent, TransformComponent>())
        {
            const auto& tag = reg.get<TagComponent>(entity).tag;
            const auto& p = reg.get<TransformComponent>(entity).position;
            if (tag.starts_with("Confetti"))
            {
                if (confetti++ == 0) firstConfetti = p;
                else mConfettiSpread = (std::max)(mConfettiSpread, glm::length(p - firstConfetti));
            }
            if (tag == "Ball")
            {
                mBallMaxX = (std::max)(mBallMaxX, p.x);
                if (p.x > 12.65f && std::abs(p.z) < 2.5f) mGoalSeen = true; // fully over the east goal line
                if (mGoalSeen && std::abs(p.x) < 0.01f && std::abs(p.z) < 0.01f) mKickoffSeen = true;
            }
            // Bodies stay on the field or inside a goal box (x in 12..14, z in -2.5..2.5).
            const bool inGoal = std::abs(p.x) <= 14.1f && std::abs(p.z) < 2.6f;
            if ((tag == "Ball" || tag == "Player" || tag == "Player2") &&
                ((std::abs(p.x) > 12.1f && !inGoal) || std::abs(p.z) > 8.1f || p.y < -0.1f))
                throw std::runtime_error("Body escaped the static field");
            if (tag == "Camera" && p != glm::vec3(0,19,-19)) throw std::runtime_error("Editor camera consumed gameplay input");
            if ((tag == "Field" || tag.ends_with("Border") || tag.ends_with("Wall")) && reg.get<RigidbodyComponent>(entity).type != RigidbodyType::Static)
                throw std::runtime_error("Field/border is not static");
            if (reg.all_of<ScriptComponent>(entity) && !mEngine->GetScripts().GetError(entity).empty())
                throw std::runtime_error(mEngine->GetScripts().GetError(entity));
        }
        // Goal confetti is spawned from Prefabs/ and removes itself after its lifetime.
        mConfettiMax = (std::max)(mConfettiMax, confetti);
        if (mConfettiMax > 0 && confetti == 0) mConfettiCleared = true;
        if (mGameSteps >= 840)
        {
            if (mUISmokeStage != 3)
            {
                throw std::runtime_error("Ballfield UI validation did not complete");
            }
            if (mBallMaxX < 3) throw std::runtime_error("Player did not physically push the ball");
            if (!mGoalSeen) throw std::runtime_error("Ball never entered the east goal");
            if (!mKickoffSeen) throw std::runtime_error("No kickoff after the goal");
            if (mConfettiMax == 0 || !mConfettiCleared) throw std::runtime_error("Goal confetti was not spawned and removed");
            if (mConfettiSpread < .5f) throw std::runtime_error("Confetti did not spread: particles share the same trajectory");
            std::cout << "GAME_SMOKE_PASS: standalone, Lua controls, two players, ball pushed into goal, kickoff, prefab spawn/destroy, static field/borders/goals; max_ball_x=" << mBallMaxX << " confetti=" << mConfettiMax << " confetti_spread=" << mConfettiSpread << std::endl;
            mGameSmoke = false;
            if (!mEngine->RequestQuit() || !HandleGameQuit())
            {
                throw std::runtime_error("Standalone game quit request failed");
            }
        }
    }
    catch (const std::exception& error) { std::cerr << "GAME_SMOKE_FAIL: " << error.what() << std::endl; mGameSmoke = false; PostQuitMessage(2); }
}

namespace
{
    // Command line:
    //   Try2.exe                                   editor with the sample project (engine demos)
    //   Try2.exe --project <folder|file.lsproject> editor with a project
    //   Try2.exe --new-project <folder> [--name N] create a project, then open it in the editor
    //   --show-editor                              start with the editor UI visible (otherwise ~ toggles it)
    //   Try2.exe --play --project <p> [--scene S]  game window (what the editor's Play starts)
    //            [--play-manifest <game.json>] [--no-hot-reload]
    //   Try2.exe [--project <p>] --game <manifest> standalone game from a game.json manifest
    //   Test modes: --lua-smoke, --terrain-smoke, --game-smoke <manifest>, --project-smoke create|reopen
    //   --game-startup-smoke <manifest> loads the game, draws the startup scene and exits.
    struct Options
    {
        std::wstring project, newProject, projectName, scene, game;
        std::wstring playManifest;
        bool play = false, noHotReload = false, gameSmoke = false, luaSmoke = false, terrainSmoke = false, showEditor = false;
        bool editorSmoke = false;
        bool editorPreview = false;
        bool materialSmoke = false;
        bool renderStateSmoke = false;
        bool gameStartupSmoke = false;
        std::string projectSmoke;
    };

    Options ParseOptions(const std::vector<std::wstring>& args)
    {
        Options o;
        const auto value = [&](size_t& i) -> const std::wstring&
        {
            if (i + 1 >= args.size()) throw std::runtime_error("Missing value after " + AssetPaths::ToUtf8(args[i]));
            return args[++i];
        };
        for (size_t i = 1; i < args.size(); ++i)
        {
            const auto& a = args[i];
            if (a == L"--project") o.project = value(i);
            else if (a == L"--new-project") o.newProject = value(i);
            else if (a == L"--name") o.projectName = value(i);
            else if (a == L"--play") o.play = true;
            else if (a == L"--play-manifest") o.playManifest = value(i);
            else if (a == L"--scene") o.scene = value(i);
            else if (a == L"--no-hot-reload") o.noHotReload = true;
            else if (a == L"--show-editor") o.showEditor = true;
            else if (a == L"--game" || a == L"--game-smoke" || a == L"--game-startup-smoke")
            {
                o.gameSmoke = a == L"--game-smoke";
                o.gameStartupSmoke = a == L"--game-startup-smoke";
                o.game = value(i);
            }
            else if (a == L"--lua-smoke") o.luaSmoke = true;
            else if (a == L"--material-smoke") o.materialSmoke = true;
            else if (a == L"--render-state-smoke")
            {
                o.renderStateSmoke = true;
            }
            else if (a == L"--editor-preview") o.editorPreview = true;
            else if (a == L"--editor-smoke") o.editorSmoke = true;
            else if (a == L"--terrain-smoke") o.terrainSmoke = true;
            else if (a == L"--project-smoke") o.projectSmoke = AssetPaths::ToUtf8(value(i));
            else throw std::runtime_error("Unknown option " + AssetPaths::ToUtf8(a) +
                "\nUsage: Try2.exe [--project <folder|.lsproject>] [--new-project <folder> [--name N]] "
                "[--play [--scene <scene.json>]] [--game <game.json>]");
        }
        if (!o.project.empty() && !o.newProject.empty()) throw std::runtime_error("Use either --project or --new-project");
        if (o.play && !o.game.empty()) throw std::runtime_error("Use either --play or --game");
        if (!o.playManifest.empty() && !o.play)
        {
            throw std::runtime_error("--play-manifest requires --play");
        }
        return o;
    }
}

int main(int argc, char** argv)
{
    if (argc == 2 && std::string_view(argv[1]) == "--build-info")
    {
        std::cout << CrashReporter::BuildInfoJson() << '\n';
        return EXIT_SUCCESS;
    }

    CrashReporter::Session crashSession;
    bool quietErrors = false; // Hidden test runs report on stderr instead of a dialog.
    try
    {
        int argumentCount = 0;
        auto** arguments = CommandLineToArgvW(GetCommandLineW(), &argumentCount);
        if (!arguments) throw std::runtime_error("Cannot parse command line");
        std::vector<std::wstring> args(arguments, arguments + argumentCount);
        LocalFree(arguments);
        const Options options = ParseOptions(args);
        quietErrors = options.renderStateSmoke || options.materialSmoke || options.editorPreview ||
            options.editorSmoke || options.terrainSmoke || options.gameStartupSmoke || !options.projectSmoke.empty();
        ConfigureRuntimeDirectory(); // Engine files (shaders) are read relative to the engine folder.

        // Every run works inside one project; without --project it is the engine's sample project.
        ProjectInfo project;
        if (!options.newProject.empty())
        {
            const std::filesystem::path folder(options.newProject);
            const auto name = options.projectName.empty() ? folder.filename().wstring() : options.projectName;
            project = Project::Create(folder, AssetPaths::ToUtf8(name));
            std::cout << "Created project " << AssetPaths::ToUtf8(project.file) << std::endl;
        }
        else if (!options.project.empty()) project = Project::Open(options.project);
        else project = Project::OpenSample();
        Project::SetActive(project);
        CrashReporter::Record("Project", project.name);

        std::string gameScene;
        std::string manifestScene;
        std::filesystem::path gameUI;
        std::wstring title = L"LS Engine | " + AssetPaths::FromUtf8(project.name).wstring();
        const auto& gameManifest = options.play ? options.playManifest : options.game;
        if (!gameManifest.empty())
        {
            const auto manifest = AssetPaths::Resolve(AssetPaths::FindRoot(), AssetPaths::ToUtf8(gameManifest));
            std::ifstream file(manifest);
            if (!file) throw std::runtime_error("Cannot open game manifest");
            const auto data = nlohmann::json::parse(file);
            manifestScene = data.at("scene").get<std::string>();
            if (!options.play)
            {
                gameScene = manifestScene;
                if (gameScene.empty())
                {
                    throw std::runtime_error("Game scene must not be empty");
                }
                const auto controls = data.value("controls", "");
                title = AssetPaths::FromUtf8(data.value("title", "LS Engine Game") +
                    (controls.empty() ? "" : " | " + controls)).native();
            }
            const auto uiPath = AssetPaths::FromUtf8(data.value("ui", ""));
            if (!uiPath.empty())
            {
                gameUI = manifest.parent_path() / uiPath;
            }
        }
        std::wstring playTitle;
        if (options.play)
        {
            gameScene = options.scene.empty()
                ? (options.renderStateSmoke ? "Scenes/MaterialRenderStatesDemo.json" :
                    (options.materialSmoke ? "Scenes/MaterialsDemo.json" : project.startupScene))
                : AssetPaths::ToUtf8(std::filesystem::path(options.scene));
            if (gameScene.empty()) throw std::runtime_error("The project has no startupScene; pass --scene <scene.json>");
            playTitle = AssetPaths::FromUtf8(project.name).wstring() + L" | Play: " +
                AssetPaths::FromUtf8(gameScene).stem().wstring();
            title = playTitle + L" (loading)";
        }

        HINSTANCE hInstance = GetModuleHandle(nullptr);
        TestApp theApp(hInstance, options.luaSmoke, gameScene, title, options.gameSmoke, options.terrainSmoke);
        if (options.gameStartupSmoke)
        {
            theApp.EnableGameStartupSmoke();
        }
        if (options.editorSmoke || options.editorPreview || options.materialSmoke || options.renderStateSmoke)
        {
            theApp.SetEditorSmoke(options.editorPreview, options.materialSmoke, options.renderStateSmoke);
        }
        if (!options.play && options.game.empty() && (!options.scene.empty() || options.materialSmoke || options.renderStateSmoke))
        {
            const std::string defaultScene = options.renderStateSmoke
                ? "Scenes/MaterialRenderStatesDemo.json" : "Scenes/MaterialsDemo.json";
            theApp.SetEditorStartupScene(options.scene.empty() ? defaultScene : AssetPaths::ToUtf8(options.scene));
        }
        if (options.play)
        {
            theApp.SetPlayWindow(playTitle, gameUI.empty());
        }
        if (!options.projectSmoke.empty()) theApp.SetProjectSmoke(options.projectSmoke);
        if (!theApp.Initialize())
        {
            return options.gameStartupSmoke ? EXIT_FAILURE : EXIT_SUCCESS;
        }
        if (!gameUI.empty())
        {
            theApp.LoadGameUI(gameUI, manifestScene);
        }
        if (options.noHotReload) theApp.GetEngine()->GetScripts().SetHotReload(false);

        ImGuiBridge::SetEngine(theApp.GetEngine());
        if (!ImGuiBridge::IsVisible() && (options.luaSmoke || options.terrainSmoke || !options.projectSmoke.empty() || (options.showEditor && !options.play && options.game.empty())))
        {
            // Exercise the real editor initialization/toggle path too.
            InputState toggle{};
            toggle.keysPressed[VK_OEM_3] = true;
            ImGuiBridge::ProcessInput(toggle);
        }

        const int code = theApp.Run();
        EditorPlayWindow::Shutdown(); // A running game window closes with the editor.
        CrashReporter::Record("Application exit", std::to_string(code));
        return code;
    }
    catch (DxException& e)
    {
        CrashReporter::Record("Direct3D startup error", AssetPaths::ToUtf8(e.ToString()));
        if (quietErrors) { std::cerr << "Startup D3D failure: HRESULT " << e.ErrorCode << std::endl; return EXIT_FAILURE; }
        MessageBox(nullptr, e.ToString().c_str(), L"HR Failed", MB_OK);
        return EXIT_FAILURE;
    }
    catch (const std::exception& e)
    {
        CrashReporter::Record("Application error", e.what());
        std::cerr << e.what() << std::endl;
        if (quietErrors) return EXIT_FAILURE;
        MessageBoxA(nullptr, e.what(), "Startup failed", MB_OK | MB_ICONERROR);
        return EXIT_FAILURE;
    }
}
