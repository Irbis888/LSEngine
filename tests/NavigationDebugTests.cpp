#include "Engine.h"
#include "D3DRenderAdapter.h"
#include "AssetPaths.h"
#include "Navigation/NavigationSystem.h"

#include <chrono>
#include <iostream>
#include <stdexcept>
#include <thread>

namespace ImGuiBridge
{
    bool WantsCaptureInput()
    {
        return false;
    }

    bool IsCameraRotationAllowed()
    {
        return true;
    }
}

bool Editor_IsPhysicsEnabled()
{
    return false;
}

namespace
{
    void Check(bool condition, const char* message)
    {
        if (!condition)
        {
            throw std::runtime_error(message);
        }
    }
}

int main(int argc, char** argv)
{
    try
    {
        Check(argc >= 2, "Expected the engine project root");
        const auto project = std::filesystem::absolute(AssetPaths::FromUtf8(argv[1]));
        std::filesystem::current_path(project);
        const auto instance = GetModuleHandleW(nullptr);
        WNDCLASSW windowClass{};
        windowClass.hInstance = instance;
        windowClass.lpfnWndProc = DefWindowProcW;
        windowClass.lpszClassName = L"NavigationDebugTests";
        Check(RegisterClassW(&windowClass) != 0, "Window registration failed");
        const auto window = CreateWindowW(windowClass.lpszClassName, L"Navigation debug integration",
            WS_OVERLAPPEDWINDOW, 0, 0, 96, 96, nullptr, nullptr, instance, nullptr);
        Check(window != nullptr, "Could not create test window");
        {
            D3DRenderAdapter renderer;
            renderer.Init(window, 96, 96);
            GameTimer timer;
            timer.Reset();
            timer.Tick();
            Engine engine(&renderer, project);
            engine.Init(timer, "Scenes/NavigationDemo.json", false);
            InputState input{};
            const auto frame = [&]()
            {
                std::this_thread::sleep_for(std::chrono::milliseconds(2));
                timer.Tick();
                FrameContext context{timer, input, 1.0f / 60};
                renderer.BeginFrame();
                engine.Update(context);
                engine.Draw(context);
                renderer.EndFrame();
            };
            const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(20);
            while (engine.IsSceneLoading() && std::chrono::steady_clock::now() < deadline)
            {
                frame();
            }
            Check(!engine.IsSceneLoading() && engine.GetSceneLoadProgress().error.empty(),
                "Navigation demo scene failed to load");
            Check(engine.GetNavigation().HasNavMesh(), "Navigation demo asset was not loaded");
            std::string error;
            Check(engine.BeginPlay(error), "Navigation demo Play failed");
            engine.GetNavigation().GetDebugOptions().enabled = true;
            std::cout << "NAV DEBUG TEST: drawing normal scene" << std::endl;
            frame();
            std::cout << "NAV DEBUG TEST: normal scene complete" << std::endl;
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
            timer.Tick();
            FrameContext editorContext{timer, input, 1.0f / 60};
            renderer.BeginFrame();
            engine.Update(editorContext);
            renderer.BeginScene(true, true);
            engine.Draw(editorContext);
            renderer.EndScene();
            renderer.EndFrame();
            std::cout << "NAV DEBUG TEST: editor scene complete" << std::endl;
            engine.EndPlay();
            engine.Shutdown();
            renderer.FlushCommandQueue();
        }
        DestroyWindow(window);
        UnregisterClassW(windowClass.lpszClassName, instance);
        std::cout << "NAVIGATION_DEBUG_TESTS_PASS" << std::endl;
        return 0;
    }
    catch (const std::exception& error)
    {
        std::cerr << "FAIL: " << error.what() << std::endl;
        return 1;
    }
}
