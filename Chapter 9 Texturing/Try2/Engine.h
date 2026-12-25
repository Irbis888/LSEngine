#pragma once

#include "Commons.h"
#include "World.h"
#include "ResourceManager.h"
#include "JobSystem.h"
#include "AnimationSystem.h"
#include "ParticleSystem.h"
#include "AnimationDemoController.h"
#include "Project.h"
#include <chrono>
#include <filesystem>
#include <utility>

class PhysicsSystem;
class ScriptSystem;
class TerrainSystem;
namespace Navigation
{
    class NavigationSystem;
}

class Engine
{
private:
    struct PendingScene;
    std::unique_ptr<PendingScene> mPendingScene;
    std::unique_ptr<World> mRetiredWorld;
    void PumpSceneLoading();
    uint64_t mSceneGeneration = 1;
    bool mStartupScene = false;
    bool mStandalone = false;
    enum class ModalPause
    {
        None,
        GameUI,
        SceneUI,
        Tactical
    };
    ModalPause mModalPause = ModalPause::None;
    uint64_t mGameplayInputGeneration = 1;
    bool mQuitRequested = false;
    void InvalidateGameplayInput();
    void ChangeModalPause(ModalPause pause);

    std::filesystem::path mAssetRoot;
    ProjectInfo mProject; // Settings of the project at mAssetRoot (file is empty without a .lsproject).
    std::string mQueuedRestore;
    ScriptSystem* mScripts = nullptr; // Owned by updateSystems; runs as a real ISystem.
	World world;

	std::vector<std::unique_ptr<ISystem>> updateSystems;
	std::vector<std::unique_ptr<ISystem>> physicsSystems;
	std::vector<std::unique_ptr<ISystem>> renderSystems;

    IRenderAdapter* mRenderAdapter;
	JobSystem mJobs; // Must outlive ResourceManager's submitted work.
	ResourceManager mResourceManager;
    std::unique_ptr<TerrainSystem> mTerrain;
#if defined(LSENGINE_WITH_NAVIGATION)
    std::unique_ptr<Navigation::NavigationSystem> mNavigation;
#endif
    AnimationSystem mAnimation{mResourceManager, mJobs};
    ParticleSystem mParticles{mResourceManager};
    AnimationDemoController mAnimationDemo;
    bool mAnimationDemoOwnsScriptSession = false;
public:
    static constexpr const char* DefaultScenePath = "Scenes/TerrainDemo.json";
    Engine(IRenderAdapter* renderer, std::filesystem::path assetRoot = {});
    ~Engine();
    void Shutdown();
    struct SceneLoadProgress
    {
        bool active = false;
        size_t created = 0;
        size_t total = 0;
        std::string path;
        std::string error;
    };
    const SceneLoadProgress& GetSceneLoadProgress() const { return mSceneProgress; }
    bool IsSceneLoading() const { return mSceneProgress.active || !mQueuedRestore.empty(); }
    struct SceneLoadingBudget
    {
        double initialMilliseconds = 8.0;
        double streamingMilliseconds = 4.0;
    };
    void SetSceneLoadingBudget(const SceneLoadingBudget& budget);
    const SceneLoadingBudget& GetSceneLoadingBudget() const { return mSceneLoadingBudget; }

    // standalone: a game process (no editor; Play starts after the scene loads).
    // freeCamera: keep the fly camera in standalone mode (left mouse button held), as the
    // editor's Play window does; shipped games (--game) control their camera themselves.
	void Init(const GameTimer& gt, const std::string& startupScene = {}, bool standalone = false, bool freeCamera = false);
    uint64_t GetSceneGeneration() const
    {
        return mSceneGeneration;
    }
    IRenderAdapter& GetRenderer()
    {
        return *mRenderAdapter;
    }
    bool IsStandalone() const { return mStandalone; }
	void Update(const FrameContext& context);
	void PhysicsUpdate(const FrameContext& context);
	void Draw(const FrameContext& context);

	World& GetWorld() { return world; }
	entt::registry& GetRegistry() { return world.registry; }
	ResourceManager& GetResources() { return mResourceManager; }
    PhysicsSystem& GetPhysics(); // Available after Init, before Shutdown.
    ScriptSystem& GetScripts();
    JobSystem& GetJobs()
    {
        return mJobs;
    }
    TerrainSystem& GetTerrain();
#if defined(LSENGINE_WITH_NAVIGATION)
    Navigation::NavigationSystem& GetNavigation();
#endif
    bool BeginPlay(std::string& outError);
    void EndPlay();
    bool IsPlaying() const;
    bool IsGameplayPaused() const;
    bool IsScenePauseMenuOpen() const;
    bool ToggleScenePauseMenu(bool hasPauseMenu);
    bool ToggleTacticalPause();
    bool IsTacticallyPaused() const { return IsPlaying() && mModalPause == ModalPause::Tactical; }
    bool SetScenePauseMenuOpen(bool open, bool hasPauseMenu);
    void SetGameUIModal(bool modal);
    uint64_t GetGameplayInputGeneration() const
    {
        return mGameplayInputGeneration;
    }
    bool RequestQuit();
    bool IsQuitRequested() const
    {
        return mQuitRequested;
    }
    ParticleSystem& GetParticles() { return mParticles; }
    AnimationSystem& GetAnimation()
    {
        return mAnimation;
    }
    AnimationDemoController& GetAnimationDemo()
    {
        return mAnimationDemo;
    }
    bool IsAnimationDemoUsingScript();
    bool SetAnimationDemoSimulation(bool simulate, std::string& error);
    bool RestorePlaySnapshot(const std::string& path, std::string& outError);
    const std::filesystem::path& GetAssetRoot() const { return mAssetRoot; }
    const ProjectInfo& GetProject() const { return mProject; }

    // keepRuntimeMeshIds is for Play snapshots only; runtimeOnlyMeshes reports meshes
    // without a source description (saved as session ids, not loadable after restart).
    // portableOnly writes a file for another process (Play window): no session mesh ids.
	bool SaveScene(const std::string& path, std::string& outError, bool keepRuntimeMeshIds = false,
        size_t* runtimeOnlyMeshes = nullptr, bool portableOnly = false);
	bool LoadScene(const std::string& path, std::string& outError);
    bool LoadRuntimeScene(const std::string& path, std::string& outError);
    // File of the last completely loaded scene; Play snapshot restores do not change it.
    const std::string& GetScenePath() const { return mScenePath; }
    // After "Save As": later saves of the current scene go to the new file.
    void SetScenePath(const std::string& path) { mScenePath = path; }
    // Material hot reload runs with the same switch as script hot reload (toolbar "Hot reload",
    // --no-hot-reload). The last change or rejection, for the editor's status line.
    std::string TakeMaterialReloadNotice()
    {
        return std::exchange(mMaterialReloadNotice, {});
    }
    uint64_t GetMaterialReloadCount() const
    {
        return mMaterialReloadCount;
    }
    // One pass right now, independent of the polling interval (used by tests).
    void PumpMaterialHotReload();
private:
    bool RequestScene(const std::string& path, std::string& outError, bool restore);
    std::chrono::steady_clock::time_point mNextMaterialScan{};
    std::string mMaterialReloadNotice;
    uint64_t mMaterialReloadCount = 0;
    std::string mScenePath;
    std::optional<std::string> mPlayScenePath;
    SceneLoadProgress mSceneProgress;
    SceneLoadingBudget mSceneLoadingBudget;
};
