#include "Editor/ThumbnailManager.h"
#include "ImGuiBridge.h"

#include "ImGuiPlatform.h"
#include "Editor/EditorContext.h"
#include "Editor/EditorLayout.h"
#include <AssetPaths.h>
#include <filesystem>

#include <imgui.h>
#include <imgui_impl_win32.h>
#include <imgui_impl_dx12.h>

#include <D3DRenderAdapter.h>
#include <Engine.h>
#include <World.h>
#include <SceneUI.h>

#include <vector>

extern IMGUI_IMPL_API LRESULT ImGui_ImplWin32_WndProcHandler(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam);

namespace
{
    HINSTANCE g_AppInst = nullptr;
    Engine* g_Engine = nullptr;
    HWND g_Hwnd = nullptr;
    D3DRenderAdapter* g_Adapter = nullptr;

    bool g_Licensed = false;
    bool g_RuntimeMode = false;
    bool g_Visible = false;
    bool g_Initialized = false;
    bool g_FrameActive = false;
    ImGuiContext* g_Context = nullptr;
    SceneUI::Renderer g_SceneUI;

    struct SrvAllocator
    {
        static constexpr UINT kFirstIndex = 900;
        static constexpr UINT kCount = 64;

        ID3D12Device* device = nullptr;
        ID3D12DescriptorHeap* heap = nullptr;
        UINT increment = 0;
        D3D12_CPU_DESCRIPTOR_HANDLE heapStartCpu = {};
        D3D12_GPU_DESCRIPTOR_HANDLE heapStartGpu = {};
        std::vector<int> freeIndices;

        void Init(ID3D12Device* dev, ID3D12DescriptorHeap* srvHeap, UINT descriptorSize)
        {
            device = dev;
            heap = srvHeap;
            increment = descriptorSize;
            heapStartCpu = heap->GetCPUDescriptorHandleForHeapStart();
            heapStartGpu = heap->GetGPUDescriptorHandleForHeapStart();
            freeIndices.clear();
            for (int i = (int)kCount - 1; i >= 0; --i)
                freeIndices.push_back((int)kFirstIndex + i);
        }

        void Alloc(D3D12_CPU_DESCRIPTOR_HANDLE* outCpu, D3D12_GPU_DESCRIPTOR_HANDLE* outGpu)
        {
            IM_ASSERT(!freeIndices.empty());
            const int idx = freeIndices.back();
            freeIndices.pop_back();
            outCpu->ptr = heapStartCpu.ptr + (SIZE_T)idx * increment;
            outGpu->ptr = heapStartGpu.ptr + (SIZE_T)idx * increment;
        }

        void Free(D3D12_CPU_DESCRIPTOR_HANDLE cpu, D3D12_GPU_DESCRIPTOR_HANDLE gpu)
        {
            const int cpuIdx = (int)((cpu.ptr - heapStartCpu.ptr) / increment);
            const int gpuIdx = (int)((gpu.ptr - heapStartGpu.ptr) / increment);
            IM_ASSERT(cpuIdx == gpuIdx);
            freeIndices.push_back(cpuIdx);
        }
    };

    SrvAllocator g_SrvAlloc;

    static void OnSrvAlloc(ImGui_ImplDX12_InitInfo*, D3D12_CPU_DESCRIPTOR_HANDLE* outCpu, D3D12_GPU_DESCRIPTOR_HANDLE* outGpu)
    {
        g_SrvAlloc.Alloc(outCpu, outGpu);
    }

    static void OnSrvFree(ImGui_ImplDX12_InitInfo*, D3D12_CPU_DESCRIPTOR_HANDLE cpu, D3D12_GPU_DESCRIPTOR_HANDLE gpu)
    {
        g_SrvAlloc.Free(cpu, gpu);
    }

    void BindEditorFromEngine()
    {
        if (!g_Engine)
            return;

        EditorContext ctx;
        ctx.engine = g_Engine;
        ctx.registry = &g_Engine->GetRegistry();
        ctx.resources = &g_Engine->GetResources();
        Editor_SetContext(&ctx);
        EditorLayout::Configure(*Editor_GetContext());
    }

    void EnsureInitialized()
    {
        if (g_Initialized || !g_Adapter || !g_Hwnd)
            return;

        IMGUI_CHECKVERSION();
        g_Context = ImGui::CreateContext();
        ImGui::SetCurrentContext(g_Context);
        ImGuiIO& io = ImGui::GetIO();
        if (g_Licensed)
        {
            io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard | ImGuiConfigFlags_DockingEnable;
        }
        io.ConfigDpiScaleFonts = true;
        io.IniFilename = nullptr;
        const auto fontPath = AssetPaths::EngineRoot() / "../../IMGUI_works/Assets/Fonts/Roboto-Medium.ttf";
        if (!io.Fonts->AddFontFromFileTTF(AssetPaths::ToUtf8(fontPath).c_str(), 16.0f))
        {
            throw std::runtime_error("Bundled editor font is missing");
        }

        ImGui::StyleColorsDark();
        auto& style = ImGui::GetStyle();
        style.WindowRounding = 3;
        style.FrameRounding = 3;
        style.WindowPadding = ImVec2(10, 8);
        style.FramePadding = ImVec2(6, 4);
        style.ItemSpacing = ImVec2(8, 6);

        ImGui_ImplWin32_Init(g_Hwnd);

        const Dx12ImGuiBindings bindings = g_Adapter->GetImGuiBindings();
        g_SrvAlloc.Init(bindings.Device, bindings.SrvHeap, bindings.SrvDescriptorSize);

        ImGui_ImplDX12_InitInfo initInfo = {};
        initInfo.Device = bindings.Device;
        initInfo.CommandQueue = bindings.CommandQueue;
        initInfo.NumFramesInFlight = bindings.NumFramesInFlight;
        initInfo.RTVFormat = bindings.RtvFormat;
        initInfo.DSVFormat = bindings.DsvFormat;
        initInfo.SrvDescriptorHeap = bindings.SrvHeap;
        initInfo.SrvDescriptorAllocFn = OnSrvAlloc;
        initInfo.SrvDescriptorFreeFn = OnSrvFree;
        ImGui_ImplDX12_Init(&initInfo);

        if (g_Licensed)
        {
            BindEditorFromEngine();
        }
        g_Initialized = true;
    }
}

void ImGuiBridge::EnableDpiAwareness()
{
    ImGui_ImplWin32_EnableDpiAwareness();
}

void ImGuiBridge::SetRuntimeMode(bool game)
{
    g_RuntimeMode = game;
    if (game) { g_Licensed = false; g_Visible = false; }
}

void ImGuiBridge::SetAppInstance(HINSTANCE inst)
{
    g_AppInst = inst;
    g_Licensed = !g_RuntimeMode && ImGuiPlatform::IsLicensed(inst);
}

void ImGuiBridge::SetEngine(Engine* engine)
{
    g_Engine = engine;
    if (g_Licensed && !g_Initialized)
    {
        g_Visible = true;
        EnsureInitialized();
    }
    if (g_Initialized && g_Licensed)
        BindEditorFromEngine();
}

void ImGuiBridge::OnApplicationInit(HWND hwnd, D3DRenderAdapter* adapter)
{
    g_Hwnd = hwnd;
    g_Adapter = adapter;
    if (!g_AppInst)
        g_AppInst = (HINSTANCE)GetModuleHandle(nullptr);
    g_Licensed = !g_RuntimeMode && ImGuiPlatform::IsLicensed(g_AppInst);
}

void ImGuiBridge::OnApplicationShutdown()
{
    if (!g_Initialized)
        return;

    ImGui::SetCurrentContext(g_Context);
    if (g_Licensed)
    {
        EditorLayout::Save(*Editor_GetContext());
    }
    ImGui_ImplDX12_Shutdown();
    ImGui_ImplWin32_Shutdown();
    ImGui::DestroyContext(g_Context);
    g_Context = nullptr;
    g_SceneUI = SceneUI::Renderer{};
    g_Initialized = false;
    g_Visible = false;
}

void ImGuiBridge::OnResize()
{
    if (!g_Initialized)
        return;
    // Swapchain resize does not invalidate font textures or the DX12 backend.
}

bool ImGuiBridge::WndProcHandler(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam)
{
    if (!g_Licensed || !g_Initialized)
        return false;
    ImGui::SetCurrentContext(g_Context);
    if (ImGui_ImplWin32_WndProcHandler(hwnd, msg, wParam, lParam))
        return true;
    return false;
}

void ImGuiBridge::ProcessInput(const InputState& input)
{
    if (!g_Licensed)
        return;

    if (ImGuiPlatform::IsTogglePressed(input))
    {
        g_Visible = !g_Visible;
        if (g_Visible)
            EnsureInitialized();
    }
}

bool ImGuiBridge::IsLicensed()
{
    return g_Licensed;
}

bool ImGuiBridge::IsVisible()
{
    return g_Licensed && g_Visible && g_Initialized;
}

bool ImGuiBridge::WantsCaptureInput()
{
    if (!IsVisible())
        return false;
    return Editor_WantsInputCapture();
}

void ImGuiBridge::BeginFrame(const FrameContext& context)
{
    g_FrameActive = false;
    const bool sceneUI = g_Engine && !g_Engine->GetRegistry().view<RectTransformComponent>().empty();
    if (!IsVisible() && !sceneUI)
        return;

    EnsureInitialized();
    if (!g_Initialized)
        return;
    ImGui::SetCurrentContext(g_Context);
    if (sceneUI)
    {
        g_SceneUI.PrepareFonts(*g_Engine);
    }

    static ImGuiStyle baseStyle = ImGui::GetStyle();
    static float previousDpiScale = 0;
    const float dpiScale = ImGui_ImplWin32_GetDpiScaleForHwnd(g_Hwnd);
    if (dpiScale != previousDpiScale)
    {
        ImGui::GetStyle() = baseStyle;
        ImGui::GetStyle().ScaleAllSizes(dpiScale);
        ImGui::GetStyle().FontScaleDpi = dpiScale;
        previousDpiScale = dpiScale;
    }
    ImGui_ImplDX12_NewFrame();
    ImGui_ImplWin32_NewFrame();
    ImGui::NewFrame();
    g_FrameActive = true;

    if (IsVisible())
    {
        Editor_BeginFrame(context);
    }
}

void ImGuiBridge::RenderEditorUI(const FrameContext& context)
{
    if (!IsVisible())
        return;

    Editor_RenderUI(context);
}

void ImGuiBridge::RenderOverlay(D3DRenderAdapter* adapter)
{
    if (!g_FrameActive || !adapter)
        return;

    if (IsVisible())
    {
        const auto& context = *Editor_GetContext();
        adapter->DrawMaterialPreview(context.materialPreviewMesh, context.materialPreviewRotation);
        adapter->DrawMeshPreview(context.meshPreview);
        Editor_RenderThumbnails(*Editor_GetContext(), *adapter);
    }
    else if (g_Engine)
    {
        const auto size = ImGui::GetIO().DisplaySize;
        g_SceneUI.Draw(*g_Engine, *ImGui::GetBackgroundDrawList(), {0, 0}, {size.x, size.y});
    }
    if (g_Engine)
    {
        g_SceneUI.RenderCharacterPreview(*g_Engine);
    }
    ImGui::Render();
    g_FrameActive = false;
    ImDrawData* drawData = ImGui::GetDrawData();
    if (!drawData || drawData->TotalVtxCount == 0)
        return;

    const Dx12ImGuiBindings bindings = adapter->GetImGuiBindings();
    ID3D12DescriptorHeap* heaps[] = {bindings.SrvHeap};
    bindings.CommandList->SetDescriptorHeaps(1, heaps);
    GpuRegion editorInterface(*adapter, IsVisible() ? "Editor UI (ImGui)" : "Scene UI");
    ImGui_ImplDX12_RenderDrawData(drawData, bindings.CommandList);
}

void ImGuiBridge::DrawSceneUI(float left, float top, float width, float height)
{
    if (g_FrameActive && g_Engine)
    {
        g_SceneUI.Draw(*g_Engine, *ImGui::GetWindowDrawList(), {left, top}, {width, height});
    }
}

bool ImGuiBridge::IsCameraRotationAllowed()
{
    return !IsVisible() || Editor_GetContext()->viewport.cameraCaptured;
}
