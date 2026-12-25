#include "Application.h"
#include "TextureBenchmark.h"
#include "FrameBenchmark.h"
#include "ImGuiBridge.h"
#include "Editor/EditorContext.h"
#include <imgui.h>
#include <WindowsX.h>
#include <wrl.h>

using Microsoft::WRL::ComPtr;
using namespace std;


LRESULT CALLBACK
MainWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam)
{
    // Forward hwnd on because we can get messages (e.g., WM_CREATE)
    // before CreateWindow returns, and thus before mhMainWnd is valid.
    return Application::GetApp()->MsgProc(hwnd, msg, wParam, lParam);
}

Application* Application::mApp = nullptr;
Application* Application::GetApp()
{
    return mApp;
}

Application::Application(HINSTANCE hInstance)
    : mhAppInst(hInstance)
{


    // Only one D3DApp can be constructed.
    assert(mApp == nullptr);
    mApp = this;
}

Application::~Application()
{
    // Engine drains CPU jobs while its resource manager and renderer still exist.
    mEngine.reset();
    mRenderAdapter.reset();
}
HINSTANCE Application::AppInst() const
{
	return mhAppInst;
}

HWND Application::MainWnd()const
{
	return mhMainWnd;
}

float Application::AspectRatio()const
{
	return static_cast<float>(mClientWidth) / mClientHeight;
}

bool Application::Get4xMsaaState()const
{
	return m4xMsaaState;
}

void Application::Set4xMsaaState(bool value)
{
	if (m4xMsaaState != value)
	{
		m4xMsaaState = value;

		// Recreate the swapchain and buffers with new multisample settings.
		//CreateSwapChain();
		OnResize();
	}
}

std::unique_ptr<IRenderAdapter> Application::CreateRenderer(RenderAPI api)
{
	switch (api)
	{
	case RenderAPI::DX12:
		return std::make_unique<D3DRenderAdapter>();
	default:
		break;
	}
	return nullptr;
}



const float fixed_dt = 1.0f / 60.0f;

int Application::Run()
{
	MSG msg = { 0 };
    std::chrono::steady_clock::time_point previousFrame;
    bool modalTimerPaused = false;

	mTimer.Reset();
	float accumulator = 0.0f; // physics timer
	
	while (msg.message != WM_QUIT)
	{
		// If there are Window messages then process them.
		if (PeekMessage(&msg, 0, 0, 0, PM_REMOVE))
		{
			TranslateMessage(&msg);
			DispatchMessage(&msg);
		}
		// Otherwise, do animation/game stuff.
		else
		{
			ZoneScopedN("Engine frame CPU");
			FrameBenchmark::Instance().FrameBoundary();
            const bool modalActive = mEngine && mEngine->IsGameplayPaused();
            if (SynchronizeGameplayInput())
            {
                accumulator = 0.0f;
            }
            if (modalActive)
            {
                mTimer.Stop();
                modalTimerPaused = true;
            }
            else if (modalTimerPaused)
            {
                if (!mAppPaused)
                {
                    mTimer.Start();
                }
                modalTimerPaused = false;
            }
            mTimer.Tick();
            const auto frameNow = std::chrono::steady_clock::now();
            if (previousFrame.time_since_epoch().count())
                TracyPlot("Frame interval ms", (std::chrono::duration<double, std::milli>(frameNow - previousFrame).count()));
            previousFrame = frameNow;
			float dt = mTimer.DeltaTime();
			dt = min(dt, 0.1f);
			accumulator += dt;
			int steps = 0;
			const int maxSteps = 10;

			mFrameContext.physDT = fixed_dt;
			mFrameContext.timer = mTimer;
			mFrameContext.input = mInput;
            mFrameContext.click.reset();
            mFrameContext.pointer.reset();
            mFrameContext.edgeScrollPointer.reset();

			ImGuiBridge::ProcessInput(mInput);

			if (true)
			{


				//CalculateFrameStats();
				mRenderAdapter->BeginFrame();
				FrameContext context{ mTimer, InputState(), 0.0f };
                ImGuiBridge::BeginFrame(mFrameContext);
                ImGuiBridge::RenderEditorUI(mFrameContext);
                AfterEditorUI();
                if (SynchronizeGameplayInput())
                {
                    accumulator = 0.0f;
                }
                const bool editorVisible = ImGuiBridge::IsVisible();
                const auto& viewport = Editor_GetContext()->viewport;
                const bool sceneVisible = !editorVisible || viewport.visible || viewport.animationPreviewVisible;
                POINT cursor = {};
                const bool cursorSampled = !mMinimized && !mResizing &&
                    GetForegroundWindow() == mhMainWnd && GetCursorPos(&cursor);
                const bool cursorOverWindow = cursorSampled && GetAncestor(WindowFromPoint(cursor), GA_ROOT) == mhMainWnd;
                const bool cursorInClientCoordinates = cursorSampled && ScreenToClient(mhMainWnd, &cursor);
                const bool pointerAvailable = cursorOverWindow && cursorInClientCoordinates;
                const bool gameplayPaused = mEngine && mEngine->IsGameplayPaused();
                const bool loadingGame = mEngine && mEngine->IsPlaying() && mEngine->IsSceneLoading();
                bool sceneUIBlocked = gameplayPaused || loadingGame;
                if (sceneUIBlocked)
                {
                    // Time spent in the modal is discarded, not simulated on resume.
                    accumulator = 0.0f;
                    mFrameContext.input = {};
                    mInput = {};
                    mSceneUIConsumed = false;
                    if (mEngine->IsScenePauseMenuOpen() && !loadingGame)
                    {
                        if (editorVisible)
                        {
                            // ImGui viewport coordinates match the SceneUI drawing rectangle.
                            const auto mouse = ImGui::GetMousePos();
                            const glm::vec2 viewportSize(viewport.imageMaximum.x - viewport.imageMinimum.x,
                                viewport.imageMaximum.y - viewport.imageMinimum.y);
                            const bool inside = viewport.visible && viewport.hovered && !ImGui::GetIO().AppFocusLost;
                            const glm::vec2 point = inside ?
                                glm::vec2(mouse.x - viewport.imageMinimum.x, mouse.y - viewport.imageMinimum.y) : glm::vec2(-1.0f);
                            mSceneUIPointer.Update(*mEngine, viewportSize, point,
                                inside && ImGui::IsMouseClicked(ImGuiMouseButton_Left),
                                ImGui::IsMouseReleased(ImGuiMouseButton_Left), ImGui::IsMouseDown(ImGuiMouseButton_Left));
                        }
                        else
                        {
                            const glm::vec2 point = pointerAvailable ? glm::vec2(cursor.x, cursor.y) : glm::vec2(-1.0f);
                            mSceneUIPointer.Update(*mEngine, glm::vec2(mClientWidth, mClientHeight), point,
                                false, false, mSceneUIPointer.Captured());
                        }
                    }
                }
                else if (mEngine && !editorVisible)
                {
                    // Route scene UI and the 3D pointer using the same client-space sample.
                    const glm::vec2 point = pointerAvailable ? glm::vec2(cursor.x, cursor.y) : glm::vec2(-1.0f);
                    const bool blocked = mSceneUIPointer.Update(*mEngine, glm::vec2(mClientWidth, mClientHeight), point,
                        false, false, mSceneUIPointer.Captured());
                    sceneUIBlocked = blocked || mSceneUIConsumed;
                    if (sceneUIBlocked)
                    {
                        mFrameContext.input = {};
                    }
                    mSceneUIConsumed = false;
                }
                if (pointerAvailable && !sceneUIBlocked)
                {
                    if (editorVisible)
                    {
                        mFrameContext.pointer = viewport.scenePointer;
                    }
                    else
                    {
                        const glm::vec2 clientSize(mClientWidth, mClientHeight);
                        mFrameContext.pointer = MakeViewportPointer(glm::vec2(cursor.x, cursor.y) + 0.5f, clientSize);
                    }
                }
                if (!editorVisible && !sceneUIBlocked && cursorInClientCoordinates &&
                    mClientWidth > 0 && mClientHeight > 0 &&
                    (cursor.x < 0 || cursor.y < 0 || cursor.x >= mClientWidth || cursor.y >= mClientHeight))
                {
                    const glm::vec2 clientSize(mClientWidth, mClientHeight);
                    mFrameContext.edgeScrollPointer = glm::clamp(
                        (glm::vec2(cursor.x, cursor.y) + 0.5f) / clientSize, glm::vec2(0), glm::vec2(1));
                }
                if (editorVisible)
                {
                    if (!sceneUIBlocked && sceneVisible && viewport.sceneClick && viewport.width && viewport.height)
                    {
                        const float aspectRatio = static_cast<float>(viewport.width) / viewport.height;
                        mFrameContext.click = ViewportClick{*viewport.sceneClick, aspectRatio};
                    }
                }
                else if (!sceneUIBlocked && mFrameContext.input.mouseButtonsPressed[0] && mClientWidth > 0 && mClientHeight > 0)
                {
                    const glm::vec2 size(mClientWidth, mClientHeight);
                    const glm::vec2 point(mFrameContext.input.mouseX, mFrameContext.input.mouseY);
                    if (point.x >= 0.0f && point.y >= 0.0f && point.x < size.x && point.y < size.y)
                    {
                        mFrameContext.click = ViewportClick{(point + 0.5f) / size, size.x / size.y};
                    }
                }
                // Sample and route the pointer before any script callbacks, including fixed steps.
                while (accumulator >= fixed_dt && steps < maxSteps)
                {
                    PhysicsUpdate(mFrameContext);
                    accumulator -= fixed_dt;
                    steps++;
                    if (SynchronizeGameplayInput())
                    {
                        accumulator = 0.0f;
                        break;
                    }
                }
                Update(mFrameContext);
                if (SynchronizeGameplayInput())
                {
                    accumulator = 0.0f;
                }
                mRenderAdapter->BeginScene(editorVisible, sceneVisible);
                if (sceneVisible)
                {
                    Draw(mFrameContext);
                }
                mRenderAdapter->EndScene();
                BeforeOverlay();
				ImGuiBridge::RenderOverlay(static_cast<D3DRenderAdapter*>(mRenderAdapter.get()));
                AfterOverlay();
				mRenderAdapter->EndFrame();
				FrameBenchmark::Instance().EndCpuFrame();
				memset(mInput.keysPressed, 0, sizeof(bool) * 256);
				memset(mInput.keysReleased, 0, sizeof(bool) * 256);
				memset(mInput.mouseButtonsPressed, 0, sizeof(bool) * 8);
				memset(mInput.mouseButtonsReleased, 0, sizeof(bool) * 8);
				mInput.mouseWheelDelta = 0.0f;
				mInput.mouseDeltaX = 0.0f;
				mInput.mouseDeltaY = 0.0f;

			}
			else
			{
				Sleep(100);
			}
			FrameMark;
		}
		
	}

	if (mEngine) mEngine->Shutdown();
	if (mRenderAdapter) static_cast<D3DRenderAdapter*>(mRenderAdapter.get())->FlushCommandQueue();
	ImGuiBridge::OnApplicationShutdown();
	return (int)msg.wParam;
}

bool Application::Initialize()
{
    ImGuiBridge::EnableDpiAwareness();
	if (!InitMainWindow())
		return false;
	mRenderAdapter = Application::CreateRenderer(mRenderAPI);
	mRenderAdapter->Init(mhMainWnd, mClientWidth, mClientHeight);

	ImGuiBridge::SetAppInstance(mhAppInst);
	ImGuiBridge::OnApplicationInit(mhMainWnd, static_cast<D3DRenderAdapter*>(mRenderAdapter.get()));

	mEngine = std::make_unique<Engine>(mRenderAdapter.get());
	mEngine->Init(mTimer, mGameScene, mStandalone, mFreeCamera);

	OnResize();

	return true;
}
void Application::OnResize()
{
	if (!mRenderAdapter)
		return;
	mRenderAdapter->OnResize(mClientWidth, mClientHeight);
	ImGuiBridge::OnResize();
}

bool Application::SynchronizeGameplayInput()
{
    if (!mEngine || mGameplayInputGeneration == mEngine->GetGameplayInputGeneration())
    {
        return false;
    }
    mGameplayInputGeneration = mEngine->GetGameplayInputGeneration();
    if (mSceneUIPointer.Captured() || mInput.mouseButtons[0] || GetKeyState(VK_LBUTTON) < 0)
    {
        mSuppressLeftRelease = true;
    }
    mSceneUIPointer.Cancel(*mEngine);
    mInput = {};
    mFrameContext.input = {};
    mFrameContext.click.reset();
    mFrameContext.pointer.reset();
    mFrameContext.edgeScrollPointer.reset();
    mSceneUIConsumed = true;
    if (GetCapture() == mhMainWnd)
    {
        ReleaseCapture();
    }
    return true;
}

bool Application::RouteSceneUI(HWND window, UINT message, LPARAM coordinates)
{
    if (!mEngine || ImGuiBridge::IsVisible())
    {
        return false;
    }
    if (message == WM_KILLFOCUS || message == WM_CAPTURECHANGED || message == WM_CANCELMODE)
    {
        mSceneUIPointer.Cancel(*mEngine);
        return false;
    }
    if (message != WM_LBUTTONDOWN && message != WM_LBUTTONUP && message != WM_MOUSEMOVE)
    {
        return false;
    }
    const glm::vec2 point(GET_X_LPARAM(coordinates), GET_Y_LPARAM(coordinates));
    const bool down = message == WM_LBUTTONDOWN;
    const bool up = message == WM_LBUTTONUP;
    const bool captured = mSceneUIPointer.Captured();
    const bool blocked = mSceneUIPointer.Update(*mEngine, glm::vec2(mClientWidth, mClientHeight), point,
        down, up, down || (captured && !up));
    if (down && blocked)
    {
        SetCapture(window);
        mInput.mouseButtons[0] = false;
        mInput.mouseButtonsPressed[0] = false;
        mSceneUIConsumed = true;
        return true;
    }
    if (up && (captured || (mEngine->IsScenePauseMenuOpen() && blocked)))
    {
        if (GetCapture() == window)
        {
            ReleaseCapture();
        }
        mInput.mouseButtons[0] = false;
        mInput.mouseButtonsReleased[0] = false;
        mSceneUIConsumed = true;
        return true;
    }
    return false;
}

LRESULT Application::MsgProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam)
{
	if (ImGuiBridge::WndProcHandler(hwnd, msg, wParam, lParam))
		return true;

	switch (msg)
	{
		// WM_ACTIVATE is sent when the window is activated or deactivated.  
		// We pause the game when the window is deactivated and unpause it 
		// when it becomes active.  
	case WM_ACTIVATE:
		if (LOWORD(wParam) == WA_INACTIVE)
		{
			mAppPaused = true;
			mTimer.Stop();
		}
		else
		{
			mAppPaused = false;
            if (!mEngine || !mEngine->IsGameplayPaused())
            {
                mTimer.Start();
            }
		}
		return 0;

		// WM_SIZE is sent when the user resizes the window.  
	case WM_SIZE:
		// Save the new client area dimensions.
		mClientWidth = LOWORD(lParam);
		mClientHeight = HIWORD(lParam);
		if (true)
		{
			if (wParam == SIZE_MINIMIZED)
			{
				mAppPaused = true;
				mMinimized = true;
				mMaximized = false;
			}
			else if (wParam == SIZE_MAXIMIZED)
			{
				mAppPaused = false;
				mMinimized = false;
				mMaximized = true;
				OnResize();
			}
			else if (wParam == SIZE_RESTORED)
			{

				// Restoring from minimized state?
				if (mMinimized)
				{
					mAppPaused = false;
					mMinimized = false;
					OnResize();
				}

				// Restoring from maximized state?
				else if (mMaximized)
				{
					mAppPaused = false;
					mMaximized = false;
					OnResize();
				}
				else if (mResizing)
				{
					// If user is dragging the resize bars, we do not resize 
					// the buffers here because as the user continuously 
					// drags the resize bars, a stream of WM_SIZE messages are
					// sent to the window, and it would be pointless (and slow)
					// to resize for each WM_SIZE message received from dragging
					// the resize bars.  So instead, we reset after the user is 
					// done resizing the window and releases the resize bars, which 
					// sends a WM_EXITSIZEMOVE message.
				}
				else // API call such as SetWindowPos or mSwapChain->SetFullscreenState.
				{
					OnResize();
				}
			}
		}
		return 0;

		// WM_EXITSIZEMOVE is sent when the user grabs the resize bars.
	case WM_ENTERSIZEMOVE:
		mAppPaused = true;
		mResizing = true;
		mTimer.Stop();
		return 0;

		// WM_EXITSIZEMOVE is sent when the user releases the resize bars.
		// Here we reset everything based on the new window dimensions.
	case WM_EXITSIZEMOVE:
		mAppPaused = false;
		mResizing = false;
        if (!mEngine || !mEngine->IsGameplayPaused())
        {
            mTimer.Start();
        }
		OnResize();
		return 0;

		// WM_DESTROY is sent when the window is being destroyed.
    case WM_KILLFOCUS:
        mInput = {};
        return 0;
    case WM_CAPTURECHANGED:
        mInput.mouseButtons[0] = false;
        return 0;
	case WM_DESTROY:
		PostQuitMessage(0);
		return 0;

		// The WM_MENUCHAR message is sent when a menu is active and the user presses 
		// a key that does not correspond to any mnemonic or accelerator key. 
	case WM_MENUCHAR:
		// Don't beep when we alt-enter.
		return MAKELRESULT(0, MNC_CLOSE);

		// Catch this message so to prevent the window from becoming too small.
    case WM_DPICHANGED:
    {
        const RECT* suggested = reinterpret_cast<RECT*>(lParam);
        SetWindowPos(hwnd, nullptr, suggested->left, suggested->top,
            suggested->right - suggested->left, suggested->bottom - suggested->top, SWP_NOZORDER | SWP_NOACTIVATE);
        return 0;
    }
	case WM_GETMINMAXINFO:
		((MINMAXINFO*)lParam)->ptMinTrackSize.x = 200;
		((MINMAXINFO*)lParam)->ptMinTrackSize.y = 200;
		return 0;

	case WM_LBUTTONDOWN:
	{
        mInput.mouseX = GET_X_LPARAM(lParam);
        mInput.mouseY = GET_Y_LPARAM(lParam);
		mInput.mouseButtons[0] = true;
		mInput.mouseButtonsPressed[0] = true;
		return 0;
	}

	case WM_MBUTTONDOWN:
	{
		mInput.mouseButtons[1] = true;
		mInput.mouseButtonsPressed[1] = true;
		return 0;
	}

	case WM_RBUTTONDOWN:
	{
		mInput.mouseButtons[2] = true;
		mInput.mouseButtonsPressed[2] = true;
		return 0;
	}

	case WM_LBUTTONUP:
	{
		mInput.mouseButtons[0] = false;
		mInput.mouseButtonsReleased[0] = true;
		return 0;
	}

	case WM_MBUTTONUP:
	{
		mInput.mouseButtons[1] = false;
		mInput.mouseButtonsReleased[1] = true;
		return 0;
	}

	case WM_RBUTTONUP:
	{
		mInput.mouseButtons[2] = false;
		mInput.mouseButtonsReleased[2] = true;
		return 0;
	}

	case WM_MOUSEMOVE:
	{
		int x = GET_X_LPARAM(lParam);
		int y = GET_Y_LPARAM(lParam);

		if (mInput.firstMouse)
		{
			mInput.mouseX = x;
			mInput.mouseY = y;
			mInput.firstMouse = false;
		}

		mInput.mouseDeltaX += float(x - mInput.mouseX);
		mInput.mouseDeltaY += float(y - mInput.mouseY);

		mInput.mouseX = x;
		mInput.mouseY = y;

		return 0;
	}
	case WM_MOUSEWHEEL:
	{
		mInput.mouseWheelDelta +=
			(float)GET_WHEEL_DELTA_WPARAM(wParam) / WHEEL_DELTA;

		return 0;
	}
	case WM_KEYDOWN:
		if (!(lParam & 0x40000000)) {
			//OnKeyPressed(mTimer, wParam);
			if (!mInput.keys[wParam])
				mInput.keysPressed[wParam] = true;

			mInput.keys[wParam] = true;
		}
		return 0;
	/*case WM_MOUSEWHEEL:
		OnKeyPressed(mTimer, wParam);
		return 0;*/
	case WM_KEYUP:
		if (wParam == VK_ESCAPE)
		{
			PostQuitMessage(0);
		}
		else if ((int)wParam == VK_F2)
			Set4xMsaaState(!m4xMsaaState);
		else
		{
			mInput.keys[wParam] = false;
			mInput.keysReleased[wParam] = true;
			//break;
		}

		return 0;
	}

	return DefWindowProc(hwnd, msg, wParam, lParam);
}

bool Application::InitMainWindow()
{
	WNDCLASS wc;
	wc.style = CS_HREDRAW | CS_VREDRAW;
	wc.lpfnWndProc = MainWndProc;
	wc.cbClsExtra = 0;
	wc.cbWndExtra = 0;
	wc.hInstance = mhAppInst;
	wc.hIcon = LoadIcon(0, IDI_APPLICATION);
	wc.hCursor = LoadCursor(0, IDC_ARROW);
	wc.hbrBackground = (HBRUSH)GetStockObject(NULL_BRUSH);
	wc.lpszMenuName = 0;
	wc.lpszClassName = L"MainWnd";

	if (!RegisterClass(&wc))
	{
		MessageBox(0, L"RegisterClass Failed.", 0, 0);
		return false;
	}

	// Compute window rectangle dimensions based on requested client area dimensions.
	RECT R = { 0, 0, mClientWidth, mClientHeight };
	AdjustWindowRect(&R, WS_OVERLAPPEDWINDOW, false);
	int width = R.right - R.left;
	int height = R.bottom - R.top;

	mhMainWnd = CreateWindow(L"MainWnd", mMainWndCaption.c_str(),
		WS_OVERLAPPEDWINDOW, CW_USEDEFAULT, CW_USEDEFAULT, width, height, 0, 0, mhAppInst, 0);
	if (!mhMainWnd)
	{
		MessageBox(0, L"CreateWindow Failed.", 0, 0);
		return false;
	}

	ShowWindow(mhMainWnd, SW_SHOW);
	UpdateWindow(mhMainWnd);

	return true;
}
