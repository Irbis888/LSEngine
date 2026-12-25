#include "Engine.h"
#include "CrashReporter.h"
#include "TextureBenchmark.h"
#include "RenderSystem.h"
#include "CameraControllerSystem.h"
#include "DemoScene.h"
#include "PhysicsSystem.h"
#include "Editor/EditorContext.h"
#include "SceneSerializer.h"
#include "ScriptSystem.h"
#include "AssetPaths.h"
#include "TerrainSystem.h"
#include "Project.h"
#if defined(LSENGINE_WITH_NAVIGATION)
#include "Navigation/NavigationSystem.h"
#endif

#include <filesystem>
#include <algorithm>
#include <iostream>
#include <chrono>
#include <cmath>

namespace
{
	std::filesystem::path FindScenePath(const std::filesystem::path& root)
	{
		const char* candidates[] =
		{
            Engine::DefaultScenePath,
            "Scenes/DemoScene.json"
		};

		for (const auto& candidate : candidates)
		{
			if (std::filesystem::is_regular_file(root / candidate))
			{
				return root / candidate;
			}
		}

		return {};
	}
}

struct Engine::PendingScene
{
    struct Result
    {
        SceneSerializer::SceneData data;
        std::string error;
    };
    std::shared_ptr<Result> result;
    JobSystem::TaskHandle task;
    std::unique_ptr<World> stagedWorld;
    bool publishing = false;
    bool restore = false; // Play snapshot: keep the current scene path.
};

Engine::Engine(IRenderAdapter* renderer, std::filesystem::path assetRoot)
    : mRenderAdapter(renderer), mAssetRoot(assetRoot.empty() ? AssetPaths::FindRoot() : std::filesystem::weakly_canonical(assetRoot))
{
    // Project settings for this asset root: the active project, or a .lsproject in the folder.
    // A folder without a project file (test fixtures) works with default settings.
    if (const auto* active = Project::Active(); active && std::filesystem::equivalent(active->root, mAssetRoot))
        mProject = *active;
    else if (const auto file = Project::FindFile(mAssetRoot); !file.empty())
        mProject = Project::Open(file);
    else
    {
        mProject.root = mAssetRoot;
        mProject.name = AssetPaths::ToUtf8(mAssetRoot.filename());
    }
    std::vector<std::filesystem::path> textureDirectories;
    for (const auto& path : mProject.textureSearchPaths) textureDirectories.push_back(AssetPaths::FromUtf8(path));
    mResourceManager.SetAssetRoot(mAssetRoot, textureDirectories);
}

void Engine::Init(const GameTimer& gt, const std::string& startupScene, bool standalone, bool freeCamera) {
    mStandalone = standalone;
	const uint32_t hardwareThreads = std::thread::hardware_concurrency();
	mJobs.Init(std::min<uint32_t>(15, hardwareThreads > 1 ? hardwareThreads - 1 : 1));
	mResourceManager.InitLoading(mJobs);
	mRenderAdapter->SetResourceManager(&mResourceManager);
#if defined(LSENGINE_WITH_NAVIGATION)
    mNavigation = std::make_unique<Navigation::NavigationSystem>(mJobs, mResourceManager, mAssetRoot);
#endif
    if (!mStandalone || freeCamera)
    {
        updateSystems.push_back(std::make_unique<CameraControllerSystem>(
            [this] { return IsPlaying(); },
            [this] { return IsPlaying() && IsAnimationDemoUsingScript(); }));
    }
    auto scripts = std::make_unique<ScriptSystem>(mAssetRoot);
    auto* scriptSystem = scripts.get();
    updateSystems.push_back(std::move(scripts));
    mScripts = scriptSystem;
    mScripts->Bind(world.registry);
    mScripts->SetResources(&mResourceManager);
#if defined(LSENGINE_WITH_NAVIGATION)
    mScripts->GetRuntime().SetNavigation(mNavigation.get());
#endif
    mScripts->GetRuntime().SetSceneLoader([this](const std::string& path, std::string& error)
    {
        return LoadRuntimeScene(path, error);
    });
    mScripts->GetRuntime().SetGameControls(
        [this] { return IsGameplayPaused(); },
        [this](bool paused)
        {
            return SetScenePauseMenuOpen(paused, paused && SceneUI::HasPauseMenu(world.registry));
        },
        [this] { return RequestQuit(); });
    mScripts->SetExecutionGate(
        [this] { return !IsGameplayPaused() && !IsSceneLoading() && !IsQuitRequested(); },
        [this] { return IsScenePauseMenuOpen() && !IsSceneLoading() && !IsQuitRequested(); },
        [this] { return GetGameplayInputGeneration(); });
    mScripts->GetRuntime().SetUiProjection([this](glm::vec3 position)
    {
        return mRenderAdapter->ProjectScenePoint(position);
    });
    mScripts->SetJobs(&mJobs);
    mScripts->GetRuntime().SetParticles(&mParticles);
    mTerrain=std::make_unique<TerrainSystem>(mJobs,*mRenderAdapter,mAssetRoot);
    mScripts->GetRuntime().SetTerrain(mTerrain.get());
	physicsSystems.push_back(std::make_unique<PhysicsSystem>(mJobs,[this](auto& reg){mTerrain->ResolveContacts(reg);}));
#if defined(LSENGINE_WITH_NAVIGATION)
    renderSystems.push_back(std::make_unique<RenderSystem>(mRenderAdapter, mResourceManager, mTerrain.get(),
        &mParticles, mNavigation.get()));
#else
    renderSystems.push_back(std::make_unique<RenderSystem>(mRenderAdapter, mResourceManager, mTerrain.get(), &mParticles));
#endif

    if (!startupScene.empty())
    {
        std::string error;
        if (!LoadScene(startupScene, error)) throw std::runtime_error(error);
    }
    else if (!mProject.startupScene.empty() && std::filesystem::is_regular_file(mAssetRoot / AssetPaths::FromUtf8(mProject.startupScene)))
    {
        std::string error;
        mStartupScene = true;
        LoadScene(mProject.startupScene, error);
    }
	else if (const auto scenePath = FindScenePath(mAssetRoot); !scenePath.empty())
	{
        std::string error;
        mStartupScene = true;
        LoadScene(AssetPaths::MakeProjectRelative(mAssetRoot, AssetPaths::ToUtf8(scenePath)), error);
	}
    // The code-built demo uses the engine's sample models; other projects start empty.
	else if (mProject.file.empty() || mAssetRoot == AssetPaths::EngineRoot()) { DemoScene::Build(world, mResourceManager); mScripts->SceneReady(); }
    else mScripts->SceneReady();
#if defined(LSENGINE_WITH_NAVIGATION)
    if (mScenePath.empty() && !IsSceneLoading())
    {
        mNavigation->OnSceneReady(world.registry, GetSceneGeneration());
    }
#endif
}

Engine::~Engine()
{
	Shutdown();
}
void Engine::Shutdown()
{
    EndPlay(); // OnDestroy runs while the world and resources still exist.
    if (mScripts) mScripts->StopHotReload(); // Its watcher task runs on mJobs.
#if defined(LSENGINE_WITH_NAVIGATION)
    if (mNavigation)
    {
        if (mScripts)
        {
            mScripts->GetRuntime().SetNavigation(nullptr);
        }
        mNavigation->Shutdown();
        mNavigation.reset();
    }
#endif
	mResourceManager.ShutdownLoading();
    if(mTerrain)mTerrain->Shutdown();
	mJobs.Shutdown();
    mPendingScene.reset();
    mSceneProgress.active = false;
    mQueuedRestore.clear();
    mRetiredWorld.reset();
	mRenderAdapter->SetResourceManager(nullptr);
}
void Engine::Update(const FrameContext& context)
{
    if (IsQuitRequested())
    {
        return;
    }
    const bool wasPaused = IsGameplayPaused();
    PumpSceneLoading();
    if (IsQuitRequested())
    {
        return;
    }
    if (wasPaused || IsGameplayPaused())
    {
        if (mScripts && IsScenePauseMenuOpen() && !IsSceneLoading())
        {
            mScripts->UpdatePausedUI();
        }
        return;
    }
    if (!IsSceneLoading() && (mAnimationDemo.simulate || IsPlaying()))
    {
        const bool typing = ImGui::GetCurrentContext() && ImGui::GetIO().WantTextInput;
        mAnimationDemo.Update(world.registry, GetSceneGeneration(), context.input,
            glm::clamp(context.timer.DeltaTime(), 0.0f, 0.1f), IsPlaying(), typing);
    }
    if(mTerrain)mTerrain->Update(world.registry,context);
    // Before the systems run, so a restarted script instance initializes in this frame's Sync.
    if (mScripts && !IsSceneLoading()) mScripts->PumpHotReload();
    if (mScripts && mScripts->IsHotReloadEnabled() && !IsSceneLoading())
    {
        const auto now = std::chrono::steady_clock::now();
        if (now >= mNextMaterialScan)
        {
            mNextMaterialScan = now + std::chrono::milliseconds(250);
            PumpMaterialHotReload();
        }
    }
	if (context.input.keysPressed[VK_F5])
	{
		mRenderAdapter->ReloadShaders();
	}

	for (auto& system : updateSystems)
	{
        if (IsGameplayPaused() || IsQuitRequested())
        {
            break;
        }
        if (system.get() == mScripts && (IsSceneLoading() ||
            (mAnimationDemoOwnsScriptSession && mAnimationDemo.overrideParameters)))
        {
            continue;
        }
		system->Update(world.registry, context);
	}
#if defined(LSENGINE_WITH_NAVIGATION)
    if (mNavigation && !IsSceneLoading())
    {
        mNavigation->Update(world.registry, context);
    }
#endif
}
void Engine::PumpMaterialHotReload()
{
    const auto result = mResourceManager.ReloadChangedMaterialAssets();
    for (const auto& file : result.reloaded)
    {
        std::cout << "[Material] Hot reload: " << file << std::endl;
        mMaterialReloadNotice = "Material reloaded: " + file;
        ++mMaterialReloadCount;
    }
    for (const auto& error : result.errors)
    {
        std::cerr << "[Material] Hot reload rejected (running version kept): " << error << std::endl;
        mMaterialReloadNotice = "Material reload rejected (running version kept): " + error;
    }
    // Components show the state of their file; one whose first load failed retries, so fixing
    // a broken file (or creating its missing parent) brings the material in without a restart.
    for (auto entity : world.registry.view<MaterialComponent>())
    {
        auto& component = world.registry.get<MaterialComponent>(entity);
        if (component.assetPath.empty())
        {
            continue;
        }
        if (component.material != 0)
        {
            component.error = mResourceManager.GetMaterialAssetError(component.assetPath);
            continue;
        }
        try
        {
            component.material = mResourceManager.LoadMaterialAsset(component.assetPath);
            component.error.clear();
            std::cout << "[Material] Loaded after fix: " << component.assetPath << std::endl;
            mMaterialReloadNotice = "Material loaded after fix: " + component.assetPath;
            ++mMaterialReloadCount;
        }
        catch (const std::exception& error)
        {
            if (component.error != error.what())
            {
                component.error = error.what();
                std::cerr << "[Material] " << component.error << std::endl;
            }
        }
    }
}

void Engine::PhysicsUpdate(const FrameContext& context)
{
    if (IsGameplayPaused() || IsQuitRequested())
    {
        return;
    }
	if (IsSceneLoading() || (!IsPlaying() && (mStandalone || !Editor_IsPhysicsEnabled())))
		return;

    if (mScripts) mScripts->FixedUpdate(context);
    if (IsGameplayPaused() || IsSceneLoading() || IsQuitRequested())
    {
        return;
    }
    // Do not let bodies fall through terrain which has not been published yet.
    for(auto e:world.registry.view<TerrainComponent>())
        if(world.registry.get<TerrainComponent>(e).collision&&!mTerrain->GetResource(e))return;
	for (auto& system : physicsSystems)
	{
		system->Update(world.registry, context);
	}
}

PhysicsSystem& Engine::GetPhysics()
{
    if (physicsSystems.empty()) throw std::logic_error("Physics is not initialized");
    return static_cast<PhysicsSystem&>(*physicsSystems.front());
}

ScriptSystem& Engine::GetScripts()
{
    if (!mScripts) throw std::logic_error("Scripting is not initialized");
    return *mScripts;
}
TerrainSystem& Engine::GetTerrain() { if(!mTerrain)throw std::logic_error("Terrain is not initialized");return *mTerrain; }
#if defined(LSENGINE_WITH_NAVIGATION)
Navigation::NavigationSystem& Engine::GetNavigation()
{
    if (!mNavigation)
    {
        throw std::logic_error("Navigation is not initialized");
    }
    return *mNavigation;
}
#endif
bool Engine::BeginPlay(std::string& outError)
{
    if (!mScripts || IsSceneLoading()) { outError = "Wait for the complete scene before Play"; return false; }
    if (!IsPlaying())
    {
        mModalPause = ModalPause::None;
        mQuitRequested = false;
        InvalidateGameplayInput();
        mPlayScenePath = mScenePath;
    }
    try
    {
        mScripts->BeginPlay();
#if defined(LSENGINE_WITH_NAVIGATION)
        if (mNavigation) mNavigation->BeginPlay();
#endif
        outError.clear();
        return true;
    }
    catch (const std::exception& error) { outError = error.what(); return false; }
}
void Engine::EndPlay()
{
#if defined(LSENGINE_WITH_NAVIGATION)
    if (mNavigation) mNavigation->EndPlay();
#endif
    mModalPause = ModalPause::None;
    mQuitRequested = false;
    InvalidateGameplayInput();
    if (mScripts)
    {
        mScripts->EndPlay();
    }
}
bool Engine::IsPlaying() const { return mScripts && mScripts->IsPlaying(); }

bool Engine::IsGameplayPaused() const
{
    return IsPlaying() && mModalPause != ModalPause::None;
}

bool Engine::IsScenePauseMenuOpen() const
{
    return IsGameplayPaused() && mModalPause == ModalPause::SceneUI;
}

bool Engine::ToggleScenePauseMenu(bool hasPauseMenu)
{
    if (mModalPause == ModalPause::GameUI)
    {
        return false;
    }
    return SetScenePauseMenuOpen(!IsScenePauseMenuOpen(), hasPauseMenu);
}

bool Engine::ToggleTacticalPause()
{
    if (!IsPlaying() || IsSceneLoading() || IsQuitRequested() ||
        (mModalPause != ModalPause::None && mModalPause != ModalPause::Tactical))
    {
        return false;
    }
    ChangeModalPause(IsTacticallyPaused() ? ModalPause::None : ModalPause::Tactical);
    return true;
}

void Engine::InvalidateGameplayInput()
{
    ++mGameplayInputGeneration;
    if (mScripts)
    {
        auto& runtime = mScripts->GetRuntime();
        runtime.DiscardUiClicks();
        runtime.SetInput({}, true, false);
        runtime.SetPointer(std::nullopt);
        runtime.SetClick(std::nullopt);
    }
}

void Engine::ChangeModalPause(ModalPause pause)
{
    if (mModalPause != pause)
    {
        mModalPause = pause;
        InvalidateGameplayInput();
    }
}

bool Engine::SetScenePauseMenuOpen(bool open, bool hasPauseMenu)
{
    if (!IsPlaying() || IsSceneLoading() || IsQuitRequested())
    {
        return false;
    }
    if (mModalPause == ModalPause::GameUI)
    {
        // The legacy GameUI stack owns its own navigation and dismissal.
        return open;
    }
    if (open && !IsScenePauseMenuOpen() && !hasPauseMenu)
    {
        return false;
    }
    ChangeModalPause(open ? ModalPause::SceneUI : ModalPause::None);
    return true;
}

bool Engine::RequestQuit()
{
    if (!IsPlaying())
    {
        return false;
    }
    if (!mQuitRequested)
    {
        mQuitRequested = true;
        InvalidateGameplayInput();
    }
    return true;
}

void Engine::SetGameUIModal(bool modal)
{
    // Both UI systems use the same simulation gate. An open SceneUI modal
    // owns input until it closes; the legacy GameUI screen stack is preserved.
    if (mModalPause != ModalPause::SceneUI && mModalPause != ModalPause::Tactical &&
        !IsSceneLoading() && !IsQuitRequested())
    {
        ChangeModalPause(modal && IsPlaying() ? ModalPause::GameUI : ModalPause::None);
    }
}

bool Engine::IsAnimationDemoUsingScript()
{
    const auto entity = mAnimationDemo.ControlledEntity(world.registry);
    if (entity == entt::null)
    {
        return false;
    }
    const auto* script = world.registry.try_get<ScriptComponent>(entity);
    return script && script->enabled;
}

bool Engine::SetAnimationDemoSimulation(bool simulate, std::string& error)
{
    error.clear();
    if (simulate && !mAnimationDemo.simulate)
    {
        if (IsAnimationDemoUsingScript() && !IsPlaying())
        {
            if (!BeginPlay(error))
            {
                return false;
            }
            mAnimationDemoOwnsScriptSession = true;
        }
        mAnimationDemo.simulate = true;
    }
    else if (!simulate)
    {
        if (mAnimationDemoOwnsScriptSession)
        {
            EndPlay();
            mAnimationDemoOwnsScriptSession = false;
        }
        mAnimationDemo.StopSimulation(world.registry, GetSceneGeneration());
    }
    return true;
}
bool Engine::RestorePlaySnapshot(const std::string& path, std::string& outError)
{
    EndPlay();
    try
    {
        const auto absolute = AssetPaths::Resolve(mAssetRoot, path);
        // Validate now. A parse failure keeps the current stopped scene intact.
        if (!std::filesystem::is_regular_file(absolute)) throw std::runtime_error("Play snapshot is missing: " + path);
        const auto filename = AssetPaths::ToUtf8(absolute);
        if (mPendingScene) { mQueuedRestore = filename; outError.clear(); return true; }
        return RequestScene(filename, outError, true);
    }
    catch (const std::exception& error) { outError = error.what(); return false; }
}

void Engine::Draw(const FrameContext& context)
{
    if (!IsGameplayPaused() && !IsQuitRequested())
    {
        mAnimation.Update(world.registry, context.timer.DeltaTime(), IsPlaying() || mAnimationDemo.simulate);
        if (!IsSceneLoading())
        {
            mParticles.Update(world.registry, context.timer.DeltaTime());
        }
    }
	for (auto& system : renderSystems)
	{
		system->Update(world.registry, context);
	}
}

bool Engine::SaveScene(const std::string& path, std::string& outError, bool keepRuntimeMeshIds, size_t* runtimeOnlyMeshes,
    bool portableOnly)
{
    if (IsSceneLoading()) { outError = "Scene is still loading"; return false; }
	try
	{
        const auto file = AssetPaths::Resolve(mAssetRoot, path);
        std::filesystem::create_directories(file.parent_path());
		const size_t runtimeOnly = SceneSerializer::Save(world, AssetPaths::ToUtf8(file),
            mAssetRoot, keepRuntimeMeshIds, portableOnly);
        if (runtimeOnlyMeshes) *runtimeOnlyMeshes = runtimeOnly;
		outError.clear();
		return true;
	}
	catch (const std::exception& e)
	{
		outError = e.what();
		return false;
	}
}

bool Engine::LoadScene(const std::string& path, std::string& outError)
{
    return RequestScene(path, outError, false);
}

bool Engine::LoadRuntimeScene(const std::string& path, std::string& outError)
{
    if (!IsPlaying() || IsQuitRequested())
    {
        outError = "Scene.Load requires an active Play session";
        return false;
    }
    try
    {
        const auto relative = AssetPaths::FromUtf8(path);
        if (relative.has_root_path())
        {
            throw std::runtime_error("Scene.Load expects a project-relative path");
        }
        const auto filename = AssetPaths::Resolve(mAssetRoot, path);
        if (!AssetPaths::IsInside(mAssetRoot, filename) || _wcsicmp(filename.extension().c_str(), L".json") != 0)
        {
            throw std::runtime_error("Scene.Load expects a JSON scene inside the project");
        }
        if (!std::filesystem::is_regular_file(filename))
        {
            throw std::runtime_error("Scene file not found: " + path);
        }
        return RequestScene(AssetPaths::ToUtf8(filename), outError, false);
    }
    catch (const std::exception& error)
    {
        outError = error.what();
        return false;
    }
}

bool Engine::RequestScene(const std::string& path, std::string& outError, bool restore)
{
    if (!mJobs.IsInitialized()) { outError = "Engine is not initialized"; return false; }
    if (IsSceneLoading()) { outError = "A scene load is already in progress"; return false; }
    try
    {
        CrashReporter::Record("Scene loading", path);
        auto pending = std::make_unique<PendingScene>();
        pending->result = std::make_shared<PendingScene::Result>();
        pending->restore = restore;
        if (IsPlaying() && !restore)
        {
            pending->stagedWorld = std::make_unique<World>();
            ScriptSystem::PrepareRegistry(pending->stagedWorld->registry);
        }
        const std::string filename = AssetPaths::ToUtf8(AssetPaths::Resolve(mAssetRoot, path));
        const std::string reportedPath = AssetPaths::IsInside(mAssetRoot, AssetPaths::FromUtf8(filename))
            ? AssetPaths::MakeProjectRelative(mAssetRoot, filename) : path;
        const bool cacheRuntimeResources = !restore && (mStandalone || IsPlaying());
        pending->task = mJobs.Submit([result = pending->result, filename, cacheRuntimeResources]
        {
            try { result->data = SceneSerializer::Read(filename, cacheRuntimeResources); }
            catch (const std::exception& error) { result->error = error.what(); }
            catch (...) { result->error = "Unknown scene loading error"; }
        }, JobSystem::Priority::Low);
        mPendingScene = std::move(pending);
        // Keep the old modal and its simulation frozen until a staged scene is committed.
        InvalidateGameplayInput();
        // Scenes inside the project are reported (and later saved back) by their project path.
        mSceneProgress = { true, 0, 0, reportedPath, {} };
        TextureBenchmark::Begin(path);
        outError.clear();
        return true; // Accepted: completion/errors arrive through SceneLoadProgress.
    }
    catch (const std::exception& error) { outError = error.what(); return false; }
}

void Engine::SetSceneLoadingBudget(const SceneLoadingBudget& budget)
{
    if (!std::isfinite(budget.initialMilliseconds) || budget.initialMilliseconds <= 0 ||
        !std::isfinite(budget.streamingMilliseconds) || budget.streamingMilliseconds <= 0)
        throw std::invalid_argument("Scene loading budgets must be positive");
    mSceneLoadingBudget = budget;
}

void Engine::PumpSceneLoading()
{
    ZoneScopedN("Bounded scene entity publication");
    const auto start = std::chrono::steady_clock::now();
    if (!mPendingScene && !mQueuedRestore.empty())
    {
        auto path = std::move(mQueuedRestore);
        mQueuedRestore.clear();
        std::string error;
        if (!RequestScene(path, error, true)) mSceneProgress.error = "Snapshot restore failed: " + error;
    }
    const double budgetMs = mStartupScene ? mSceneLoadingBudget.initialMilliseconds : mSceneLoadingBudget.streamingMilliseconds;
    const auto overBudget = [&]
    { return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count() >= budgetMs; };
    // Retire the previous registry gradually instead of destroying every
    // component inside the scene-switch button callback.
    while (mRetiredWorld && !overBudget())
    {
        const auto entities = mRetiredWorld->registry.storage<entt::entity>().each();
        if (entities.begin() == entities.end()) { mRetiredWorld.reset(); break; }
        const auto [entity] = *entities.begin();
        mRetiredWorld->registry.destroy(entity);
    }
    if (!mPendingScene) return;
    auto& pending = *mPendingScene;
    const auto exchangeWorld = [&]
    {
        mRetiredWorld = std::make_unique<World>();
        std::string simulationError;
        SetAnimationDemoSimulation(false, simulationError);
        mScripts->BeforeSceneChange();
        mTerrain->Reset();
#if defined(LSENGINE_WITH_NAVIGATION)
        if (mNavigation) mNavigation->Reset();
#endif
        mAnimation.ClearGraphCache();
        mParticles.Reset();
        ChangeModalPause(ModalPause::None);
        InvalidateGameplayInput();
        ++mSceneGeneration;
        world.registry.swap(mRetiredWorld->registry);
        if (pending.stagedWorld)
        {
            world.registry.swap(pending.stagedWorld->registry);
        }
        mScripts->Bind(world.registry);
    };
    if (!pending.publishing)
    {
        if (!pending.task.IsComplete()) return; // Keep drawing the current scene.
        mJobs.Wait(pending.task); // Completed only; never execute parser in a frame.
        if (!pending.result->error.empty())
        {
            mSceneProgress.error = pending.result->error;
            mSceneProgress.active = false;
            std::cerr << mSceneProgress.error << '\n';
            mPendingScene.reset();
            if (mStartupScene) { DemoScene::Build(world, mResourceManager); mScripts->SceneReady(); }
            mStartupScene = false;
            return;
        }
        // Finish retiring an older switch before exchanging registries again.
        if (mRetiredWorld) return;
        if (!pending.stagedWorld)
        {
            exchangeWorld();
        }
        mSceneProgress.total = pending.result->data.entities.size();
        pending.publishing = true;
    }
    bool keepPreviousScene = pending.stagedWorld != nullptr;
    try
    {
        auto& destination = pending.stagedWorld ? *pending.stagedWorld : world;
        size_t batch = 0;
        while (mSceneProgress.created < mSceneProgress.total &&
            (batch == 0 || !overBudget()))
        {
            SceneSerializer::CreateEntity(destination, mResourceManager,
                pending.result->data.entities[mSceneProgress.created]);
            ++mSceneProgress.created;
            ++batch;
        }
        TracyPlot("Scene entities created", int64_t(mSceneProgress.created));
        if (mSceneProgress.created == mSceneProgress.total)
        {
            if (pending.stagedWorld)
            {
                keepPreviousScene = false;
                exchangeWorld();
            }
            mSceneProgress.active = false;
            mStartupScene = false;
            CrashReporter::Record("Scene loaded", mSceneProgress.path);
            std::cout << "Loaded scene from " << mSceneProgress.path << '\n';
            if (!pending.restore)
            {
                mScenePath = mSceneProgress.path;
            }
            else if (mPlayScenePath)
            {
                mScenePath = *mPlayScenePath;
                mPlayScenePath.reset();
            }
            mPendingScene.reset();
            if (mQueuedRestore.empty())
            {
#if defined(LSENGINE_WITH_NAVIGATION)
                if (mNavigation) mNavigation->OnSceneReady(world.registry, GetSceneGeneration());
#endif
                mScripts->SceneReady();
                if (mStandalone && !IsPlaying())
                {
                    std::string error;
                    if (!BeginPlay(error)) throw std::runtime_error(error);
                }
            }
        }
    }
    catch (const std::exception& error)
    {
        mSceneProgress.error = error.what();
        mSceneProgress.active = false;
        mStartupScene = false;
        std::cerr << mSceneProgress.error << '\n';
        mPendingScene.reset();
        // A failed runtime preparation never replaces the running registry.
        if (!keepPreviousScene)
        {
            EndPlay();
        }
    }
}
