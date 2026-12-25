#include "GameUI.h"
#include "AssetPaths.h"
#include "CrashReporter.h"
#include "Engine.h"

#include <WindowsX.h>
#include <imgui_impl_dx12.h>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <fstream>
#include <iostream>
#include <iterator>

namespace
{
    constexpr ImU32 PanelColor = IM_COL32(13, 23, 30, 240);
    constexpr ImU32 TextColor = IM_COL32(240, 246, 248, 255);
    constexpr ImU32 AccentColor = IM_COL32(111, 226, 190, 255);
    constexpr float RowHeight = 32.0f;
    constexpr float Padding = 12.0f;
    constexpr float TransitionOffset = 12.0f;
    constexpr UINT FontDescriptorCount = 64;
    constexpr auto ReloadCheckInterval = std::chrono::milliseconds(250);

    ImU32 WithOpacity(ImU32 color, float opacity)
    {
        const auto alpha = static_cast<ImU32>((color >> IM_COL32_A_SHIFT) * opacity + 0.5f);
        return (color & ~IM_COL32_A_MASK) | (alpha << IM_COL32_A_SHIFT);
    }
}

GameUI::GameUI(const std::filesystem::path& path, D3DRenderAdapter& renderer)
    : mRenderer(renderer), mLayoutPath(path), mLayout(std::make_unique<Layout>())
{
    mStack.push_back({"hud", &mLayout->screens["hud"]});
    ReloadFromDisk();

    const auto bindings = renderer.GetImGuiBindings();
    const D3D12_DESCRIPTOR_HEAP_DESC heapDesc{D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, FontDescriptorCount,
        D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE, 0};
    ThrowIfFailed(bindings.Device->CreateDescriptorHeap(&heapDesc, IID_PPV_ARGS(&mHeap)));
    mDescriptorSize = bindings.SrvDescriptorSize;
    mFreeDescriptors.reserve(FontDescriptorCount);
    for (UINT index = 0; index < FontDescriptorCount; ++index)
    {
        mFreeDescriptors.push_back(FontDescriptorCount - 1 - index);
    }

    mDrawContext = ImGui::CreateContext();
    ImGui::GetIO().IniFilename = nullptr;
    auto& fonts = *ImGui::GetIO().Fonts;
    const auto fontPath = AssetPaths::EngineFontPath();
    if (!std::filesystem::is_regular_file(fontPath) ||
        !fonts.AddFontFromFileTTF(AssetPaths::ToUtf8(fontPath).c_str(), 17.0f))
    {
        fonts.AddFontDefaultVector();
        Warn("Roboto-Medium.ttf is unavailable; Cyrillic text may be missing");
    }
    ImGui_ImplDX12_InitInfo info;
    info.Device = bindings.Device;
    info.CommandQueue = bindings.CommandQueue;
    info.NumFramesInFlight = bindings.NumFramesInFlight;
    info.RTVFormat = bindings.RtvFormat;
    info.DSVFormat = bindings.DsvFormat;
    info.SrvDescriptorHeap = mHeap.Get();
    // Both atlas generations can be live while the renderer retires an older texture.
    info.UserData = this;
    info.SrvDescriptorAllocFn = [](ImGui_ImplDX12_InitInfo* init, D3D12_CPU_DESCRIPTOR_HANDLE* cpu,
        D3D12_GPU_DESCRIPTOR_HANDLE* gpu)
    {
        auto& ui = *static_cast<GameUI*>(init->UserData);
        if (ui.mFreeDescriptors.empty())
        {
            throw std::runtime_error("Game UI font descriptor heap is full");
        }
        const auto offset = static_cast<SIZE_T>(ui.mFreeDescriptors.back()) * ui.mDescriptorSize;
        ui.mFreeDescriptors.pop_back();
        *cpu = ui.mHeap->GetCPUDescriptorHandleForHeapStart();
        *gpu = ui.mHeap->GetGPUDescriptorHandleForHeapStart();
        cpu->ptr += offset;
        gpu->ptr += offset;
    };
    info.SrvDescriptorFreeFn = [](ImGui_ImplDX12_InitInfo* init, D3D12_CPU_DESCRIPTOR_HANDLE cpu,
        D3D12_GPU_DESCRIPTOR_HANDLE)
    {
        auto& ui = *static_cast<GameUI*>(init->UserData);
        const auto start = ui.mHeap->GetCPUDescriptorHandleForHeapStart();
        ui.mFreeDescriptors.push_back(static_cast<UINT>((cpu.ptr - start.ptr) / ui.mDescriptorSize));
    };
    ImGui_ImplDX12_Init(&info);
    ImGui::SetCurrentContext(nullptr);
}

GameUI::~GameUI()
{
    mRenderer.FlushCommandQueue();
    ImGui::SetCurrentContext(mDrawContext);
    ImGui_ImplDX12_Shutdown();
    ImGui::DestroyContext(mDrawContext);
}

void GameUI::Warn(const std::string& message)
{
    if (mWarnings.insert(message).second)
    {
        std::cerr << "[Game UI] " << message << '\n';
        mDiagnostic = message;
    }
}

void GameUI::Tick(bool hotReloadEnabled)
{
    const auto now = std::chrono::steady_clock::now();
    auto& top = mStack.back();
    if (top.phase != ScreenPhase::Open)
    {
        // Keep a closing modal on the stack until it stops drawing, so neither the
        // underlying screen nor the match receives input during the transition.
        if (now - top.transitionStart < top.screen->transitionDuration)
        {
            return;
        }
        if (top.phase == ScreenPhase::Exiting)
        {
            mStack.pop_back();
        }
        else
        {
            top.phase = ScreenPhase::Open;
        }
    }

    if (hotReloadEnabled && now >= mNextReloadCheck && !mPressedButton)
    {
        mNextReloadCheck = now + ReloadCheckInterval;
        ReloadFromDisk();
    }
}

void GameUI::ReloadFromDisk()
{
    try
    {
        std::ifstream file(mLayoutPath, std::ios::binary);
        if (!file)
        {
            mLastSource.reset();
            throw std::runtime_error("file is missing or unreadable");
        }

        std::string source((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
        if (mLastSource && *mLastSource == source)
        {
            return;
        }
        mLastSource = std::move(source);
        auto candidate = ParseLayout(*mLastSource);
        if (mHasValidLayout && !candidate->warnings.empty())
        {
            throw std::runtime_error(candidate->warnings.front());
        }
        InstallLayout(std::move(candidate));
        mReloadError.clear();
        mHasValidLayout = true;
    }
    catch (const std::exception& error)
    {
        const auto prefix = mHasValidLayout ? "UI reload rejected for " : "Cannot load game UI ";
        const std::string message = prefix + AssetPaths::ToUtf8(mLayoutPath.filename()) + ": " + error.what();
        if (message != mReloadError)
        {
            mReloadError = message;
            std::cerr << "[Game UI] " << mReloadError << '\n';
        }
    }
}

std::unique_ptr<GameUI::Layout> GameUI::ParseLayout(const std::string& source) const
{
    const auto document = nlohmann::json::parse(source);
    const auto& templates = document.at("templates");
    const auto& bindings = document.at("bindings");
    const auto& screens = document.at("screens");
    const auto& markers = document.at("markers");
    const auto strings = document.value("strings", nlohmann::json::object());
    if (!templates.is_object() || !screens.is_object() || !strings.is_object() ||
        !bindings.is_array() || !markers.is_array())
    {
        throw std::runtime_error("expected objects for templates, screens and strings, and arrays for bindings and markers");
    }

    auto layout = std::make_unique<Layout>();
    if (const auto locales = document.find("locales"); locales != document.end())
    {
        if (!locales->is_array() || locales->empty())
        {
            throw std::runtime_error("locales must be a non-empty array");
        }

        layout->locales.clear();
        for (const auto& localeSource : *locales)
        {
            auto locale = localeSource.get<std::string>();
            if (locale.empty() || std::find(layout->locales.begin(), layout->locales.end(), locale) != layout->locales.end())
            {
                throw std::runtime_error("empty or duplicate locale code: " + locale);
            }
            layout->locales.push_back(std::move(locale));
        }
    }

    const auto readText = [&layout](const nlohmann::json& source, const std::string& id)
    {
        LocalizedText text;
        if (source.is_string())
        {
            text.translations.emplace(DefaultLocale, source.get<std::string>());
        }
        else if (source.is_object())
        {
            for (const auto& [locale, translation] : source.items())
            {
                auto value = translation.get<std::string>();
                if (!value.empty())
                {
                    text.translations.emplace(locale, std::move(value));
                }
            }
        }
        auto& fallback = text.translations[DefaultLocale];
        if (fallback.empty())
        {
            fallback = "[Missing text: " + id + "]";
            layout->warnings.push_back(fallback);
        }
        return text;
    };
    for (const auto& [key, source] : strings.items())
    {
        layout->strings.emplace(key, readText(source, key));
    }
    for (const auto& key : bindings)
    {
        const auto name = key.get<std::string>();
        auto& value = layout->values[name];
        const auto published = mPublishedValues.find(name);
        if (published != mPublishedValues.end())
        {
            value.data = published->second;
        }
    }

    std::unordered_set<std::string> ids;
    for (const auto& [id, source] : screens.items())
    {
        auto& screen = layout->screens[id];
        const auto duration = source.value("transitionMs", screen.transitionDuration.count());
        if (duration < 1 || duration > 1000)
        {
            throw std::runtime_error("transitionMs must be between 1 and 1000 in screen " + id);
        }
        screen.transitionDuration = std::chrono::milliseconds(duration);
        const auto& panels = source.at("panels");
        if (!panels.is_array())
        {
            throw std::runtime_error("expected a panels array in screen " + id);
        }
        for (const auto& panelSource : panels)
        {
            auto& panel = screen.panels.emplace_back();
            panel.anchor = panelSource.at("anchor").get<std::string>();
            panel.width = panelSource.at("width").get<float>();
            if ((panel.anchor != "topLeft" && panel.anchor != "topRight" &&
                panel.anchor != "bottomLeft" && panel.anchor != "center") ||
                !(panel.width >= 64 && panel.width <= 760))
            {
                throw std::runtime_error("invalid panel layout in screen " + id);
            }
            const auto& widgets = panelSource.at("widgets");
            if (!widgets.is_array())
            {
                throw std::runtime_error("expected a widgets array in screen " + id);
            }
            for (const auto& widgetSource : widgets)
            {
                const auto widgetTemplate = widgetSource.value("template", "");
                auto widgetData = widgetTemplate.empty() ? nlohmann::json::object() : templates.at(widgetTemplate);
                widgetData.update(widgetSource);
                auto& widget = panel.widgets.emplace_back();
                widget.id = widgetData.at("id").get<std::string>();
                if (widget.id.empty() || !ids.insert(widget.id).second)
                {
                    throw std::runtime_error("empty or duplicate widget ID: " + widget.id);
                }
                widget.text = readText(widgetData.value("text", nlohmann::json{}), widget.id);
                widget.binding = widgetData.value("binding", "");
                if (widgetData.value("kind", "label") == "button")
                {
                    widget.action = widgetData.value("action", "");
                    const bool knownAction = widget.action == "back" || widget.action == "exit" ||
                        widget.action == "orbit" || widget.action == "zoom" || widget.action == "language" ||
                        widget.action == "crash:access-violation" || widget.action == "crash:divide-by-zero" ||
                        widget.action == "crash:assertion-failure" ||
                        (widget.action.starts_with("push:") && screens.contains(widget.action.substr(5)));
                    if (!knownAction)
                    {
                        layout->warnings.push_back("Invalid action for widget " + widget.id + ": " + widget.action);
                        widget.disabled = true;
                        widget.action.clear();
                    }
                }
            }
        }
    }

    if (!layout->screens.contains("hud") || !layout->screens.contains("pause"))
    {
        throw std::runtime_error("expected screens hud and pause");
    }
    for (auto& [id, screen] : layout->screens)
    {
        for (auto& panel : screen.panels)
        {
            for (auto& widget : panel.widgets)
            {
                if (!widget.action.empty())
                {
                    screen.focusOrder.push_back(&widget);
                }
                if (widget.binding.empty())
                {
                    continue;
                }
                const auto value = layout->values.find(widget.binding);
                if (value == layout->values.end())
                {
                    widget.ValueChanged("[Missing binding]");
                    layout->warnings.push_back("Unknown binding " + widget.binding + " for widget " + widget.id);
                    continue;
                }

                // Screens own their widgets for the session, including while hidden.
                widget.ValueChanged(value->second.data);
                layout->subscriptions.emplace_back(entt::sink{value->second.changed}.connect<&Widget::ValueChanged>(widget));
            }
        }
    }

    for (const auto& source : markers)
    {
        auto marker = templates.at(source.at("template").get<std::string>());
        marker.update(source);
        const auto tag = marker.at("tag").get<std::string>();
        auto label = readText(marker.value("text", nlohmann::json{}), tag);
        layout->markers.push_back({tag, std::move(label), marker.at("height").get<float>()});
    }
    return layout;
}

void GameUI::InstallLayout(std::unique_ptr<Layout> layout)
{
    std::vector<ScreenEntry> restoredStack;
    restoredStack.reserve(mStack.size());
    for (const auto& entry : mStack)
    {
        const auto screen = layout->screens.find(entry.id);
        if (screen == layout->screens.end())
        {
            break;
        }
        auto& restored = restoredStack.emplace_back(ScreenEntry{entry.id, &screen->second});
        if (!entry.screen->focusOrder.empty())
        {
            const auto& focusedId = entry.screen->focusOrder[entry.focusIndex]->id;
            const auto& order = restored.screen->focusOrder;
            const auto focused = std::find_if(order.begin(), order.end(), [&](const Widget* widget)
            {
                return widget->id == focusedId;
            });
            if (focused != order.end())
            {
                restored.focusIndex = static_cast<size_t>(focused - order.begin());
            }
        }
    }

    mStack = std::move(restoredStack);
    mLayout = std::move(layout);
    mButtons.clear();
    mDiagnostic.clear();
    mWarnings.clear();
    for (const auto& warning : mLayout->warnings)
    {
        Warn(warning);
    }
    const auto& locales = mLayout->locales;
    const auto active = std::find(locales.begin(), locales.end(), mActiveLocale);
    SetLocale(active == locales.end() ? locales.front() : *active);
}

const std::string& GameUI::LocalizedText::Get(std::string_view locale) const
{
    const auto translation = translations.find(locale);
    return translation == translations.end() ? translations.at(DefaultLocale) : translation->second;
}

void GameUI::Widget::SetLanguage(std::string_view locale)
{
    label = text.Get(locale);
    if (disabled)
    {
        label += " [Unavailable]";
    }
    ValueChanged(value);
}

void GameUI::Widget::ValueChanged(const std::string& newValue)
{
    value = newValue;
    display = value.empty() ? label : label + "   " + value;
}

void GameUI::Publish(std::string_view key, std::string value)
{
    mPublishedValues.insert_or_assign(std::string(key), value);
    const auto found = mLayout->values.find(key);
    if (found != mLayout->values.end() && found->second.data != value)
    {
        found->second.data = std::move(value);
        found->second.changed.publish(found->second.data);
    }
}

bool GameUI::Bounds::Contains(ImVec2 point) const
{
    return point.x >= min.x && point.x < max.x && point.y >= min.y && point.y < max.y;
}

float GameUI::ScreenEntry::Opacity(std::chrono::steady_clock::time_point now) const
{
    if (phase == ScreenPhase::Open)
    {
        return 1.0f;
    }
    const auto elapsed = std::chrono::duration<float, std::milli>(now - transitionStart).count();
    const float progress = std::clamp(elapsed / screen->transitionDuration.count(), 0.0f, 1.0f);
    const float eased = progress * progress * (3.0f - 2.0f * progress);
    return phase == ScreenPhase::Entering ? eased : 1.0f - eased;
}

void GameUI::StepCamera(int direction)
{
    mCameraAngle = (mCameraAngle + direction + 3) % 3;
    mCameraDirty = true;
    RefreshSettingsValues();
}

std::string GameUI::Translate(std::string_view key, const char* fallback) const
{
    const auto found = mLayout->strings.find(key);
    return found == mLayout->strings.end() ? fallback : found->second.Get(mActiveLocale);
}

void GameUI::RefreshSettingsValues()
{
    constexpr const char* angleNames[] = {"Center", "Right", "Left"};
    Publish("cameraAngle", Translate(angleNames[mCameraAngle], angleNames[mCameraAngle]));
    const auto zoomName = mWideView ? "Wide" : "Standard";
    Publish("cameraZoom", Translate(zoomName, zoomName));
    std::string localeLabel = mActiveLocale;
    std::transform(localeLabel.begin(), localeLabel.end(), localeLabel.begin(), [](unsigned char character)
    {
        return static_cast<char>(std::toupper(character));
    });
    Publish("language", std::move(localeLabel));
}

void GameUI::CycleLanguage()
{
    const auto& locales = mLayout->locales;
    auto next = std::find(locales.begin(), locales.end(), mActiveLocale);
    if (next != locales.end())
    {
        ++next;
    }
    SetLocale(next == locales.end() ? locales.front() : *next);
}

void GameUI::SetLocale(std::string locale)
{
    mActiveLocale = std::move(locale);
    for (auto& [id, screen] : mLayout->screens)
    {
        for (auto& panel : screen.panels)
        {
            for (auto& widget : panel.widgets)
            {
                widget.SetLanguage(mActiveLocale);
            }
        }
    }
    RefreshSettingsValues();
}

bool GameUI::SetPaused(bool paused)
{
    if (paused)
    {
        if (IsModal())
        {
            return true;
        }
        if (!mLayout || !mLayout->screens.contains("pause"))
        {
            return false;
        }
        Activate("push:pause");
        return IsModal();
    }

    if (IsModal())
    {
        mStack.resize(1);
        mButtons.clear();
        mPressedButton.reset();
        mPointer = {-1, -1};
    }
    return true;
}

void GameUI::Activate(const std::string& action)
{
    CrashReporter::Record("Game action", action);
    if (action.starts_with("push:"))
    {
        const auto nextId = action.substr(5);
        const auto& nextScreen = mLayout->screens.at(nextId);
        const auto alreadyOpen = std::find_if(mStack.begin(), mStack.end(), [&](const ScreenEntry& entry)
        {
            return entry.screen == &nextScreen;
        });
        if (alreadyOpen == mStack.end())
        {
            auto& opened = mStack.emplace_back(ScreenEntry{nextId, &nextScreen});
            opened.phase = ScreenPhase::Entering;
            opened.transitionStart = std::chrono::steady_clock::now();
            mButtons.clear();
            mPressedButton.reset();
        }
    }
    else if (action == "back" && IsModal())
    {
        auto& closing = mStack.back();
        closing.phase = ScreenPhase::Exiting;
        closing.transitionStart = std::chrono::steady_clock::now();
        mButtons.clear();
        mPressedButton.reset();
    }
    else if (action == "orbit")
    {
        StepCamera(1);
    }
    else if (action == "zoom")
    {
        mWideView = !mWideView;
        mCameraDirty = true;
        RefreshSettingsValues();
    }
    else if (action == "language")
    {
        CycleLanguage();
    }
    else if (action == "exit")
    {
        PostQuitMessage(0);
    }
    else if (action == "crash:access-violation")
    {
        CrashReporter::TestAccessViolation();
    }
    else if (action == "crash:divide-by-zero")
    {
        CrashReporter::TestDivideByZero();
    }
    else if (action == "crash:assertion-failure")
    {
        CrashReporter::TestAssertionFailure();
    }
}

bool GameUI::RouteInput(HWND window, UINT message, WPARAM key, LPARAM coordinates, InputState& gameInput)
{
    if (message == WM_KILLFOCUS || message == WM_CAPTURECHANGED)
    {
        mPressedButton.reset();
        mPointer = {-1, -1};
        if (message == WM_KILLFOCUS && GetCapture() == window)
        {
            ReleaseCapture();
        }
        return false;
    }

    if (message == WM_SIZE)
    {
        mButtons.clear();
        mPressedButton.reset();
        if (GetCapture() == window)
        {
            ReleaseCapture();
        }
        return false;
    }

    if (mStack.back().phase != ScreenPhase::Open)
    {
        return (message >= WM_KEYFIRST && message <= WM_KEYLAST) ||
            (message >= WM_MOUSEFIRST && message <= WM_MOUSELAST);
    }

    const bool wasModal = IsModal();
    if (message >= WM_KEYFIRST && message <= WM_KEYLAST)
    {
        const bool navigate = key == VK_TAB || (wasModal && (key == VK_UP || key == VK_DOWN));
        // The red player uses Enter to sprint while the HUD is active.
        const bool activate = key == VK_SPACE || (wasModal && key == VK_RETURN);
        if (message == WM_KEYDOWN && !(coordinates & 0x40000000))
        {
            if (key == VK_ESCAPE)
            {
                if (wasModal)
                {
                    Activate("back");
                }
                else if (mLayout->screens.contains("pause"))
                {
                    Activate("push:pause");
                }
                else
                {
                    PostQuitMessage(0);
                }
                if (GetCapture() == window)
                {
                    ReleaseCapture();
                }
                gameInput = {};
                return true;
            }
            if (navigate || activate)
            {
                auto& entry = mStack.back();
                const auto count = entry.screen->focusOrder.size();
                if (navigate && count > 0)
                {
                    const bool backwards = key == VK_UP || (key == VK_TAB && GetKeyState(VK_SHIFT) < 0);
                    entry.focusIndex = (entry.focusIndex + (backwards ? count - 1 : 1)) % count;
                }
                else if (activate && count > 0)
                {
                    if (GetCapture() == window)
                    {
                        ReleaseCapture();
                    }
                    Activate(entry.screen->focusOrder[entry.focusIndex]->action);
                    if (wasModal != IsModal())
                    {
                        gameInput = {};
                    }
                }
                return true;
            }
            if (!wasModal && (key == 'Q' || key == 'E'))
            {
                StepCamera(key == 'Q' ? -1 : 1);
                return true;
            }
        }
        return wasModal || navigate || activate || key == VK_ESCAPE || key == 'Q' || key == 'E' ||
            (message == WM_KEYUP && (key >= 256 || !gameInput.keys[key]));
    }

    if (message == WM_MOUSEMOVE || message == WM_LBUTTONDOWN || message == WM_LBUTTONUP)
    {
        mPointer = {static_cast<float>(GET_X_LPARAM(coordinates)), static_cast<float>(GET_Y_LPARAM(coordinates))};
        if (message == WM_LBUTTONDOWN)
        {
            for (const auto& button : mButtons)
            {
                if (button.bounds.Contains(mPointer))
                {
                    mPressedButton = button.focusIndex;
                    mStack.back().focusIndex = button.focusIndex;
                    SetCapture(window);
                    return true;
                }
            }
        }
        else if (message == WM_LBUTTONUP && mPressedButton)
        {
            const auto clicked = std::find_if(mButtons.begin(), mButtons.end(), [&](const Button& button)
            {
                return button.focusIndex == *mPressedButton && button.bounds.Contains(mPointer);
            });
            if (clicked != mButtons.end())
            {
                const auto* screen = mStack.back().screen;
                Activate(screen->focusOrder[clicked->focusIndex]->action);
            }
            mPressedButton.reset();
            ReleaseCapture();
            if (wasModal != IsModal())
            {
                gameInput = {};
            }
            return true;
        }
    }
    return (wasModal && message >= WM_MOUSEFIRST && message <= WM_MOUSELAST) ||
        (message == WM_LBUTTONUP && !gameInput.mouseButtons[0]) ||
        (message == WM_MBUTTONUP && !gameInput.mouseButtons[1]) ||
        (message == WM_RBUTTONUP && !gameInput.mouseButtons[2]);
}

void GameUI::ApplyCamera(Engine& engine)
{
    auto& registry = engine.GetRegistry();
    const auto cameras = registry.view<TransformComponent, CameraComponent>();
    const auto camera = cameras.front();
    if (camera == entt::null)
    {
        mCameraEntity = entt::null;
        if (engine.IsPlaying())
        {
            Warn("No scene camera for world labels");
        }
        return;
    }
    auto& cameraData = cameras.get<CameraComponent>(camera);
    auto& transform = cameras.get<TransformComponent>(camera);
    if (camera != mCameraEntity || mCameraSceneGeneration != engine.GetSceneGeneration())
    {
        mCameraEntity = camera;
        mCameraSceneGeneration = engine.GetSceneGeneration();
        mBaseCamera = transform;
        mBaseFov = cameraData.fov;
        mCameraDirty = true;
    }
    if (!mCameraDirty)
    {
        return;
    }
    mCameraDirty = false;
    constexpr float angles[] = {0.0f, 0.32f, -0.32f};
    const float angle = angles[mCameraAngle];
    const auto orbit = glm::rotate(glm::mat4(1.0f), angle, glm::vec3(0, 1, 0));
    transform.position = glm::vec3(orbit * glm::vec4(mBaseCamera.position, 1.0f));
    transform.rotation.y = mBaseCamera.rotation.y + angle;
    cameraData.fov = mBaseFov + (mWideView ? 0.18f : 0.0f);
}

void GameUI::DrawMarkers(ImDrawList& draw, Engine& engine, ImVec2 size, float scale)
{
    auto& registry = engine.GetRegistry();
    const auto objects = registry.view<TagComponent, TransformComponent>();
    const float fontSize = 14.0f * scale;
    const auto font = ImGui::GetFont();
    std::vector<Bounds> badges;
    badges.reserve(mLayout->markers.size());
    for (const auto& marker : mLayout->markers)
    {
        const auto found = std::find_if(objects.begin(), objects.end(), [&](entt::entity entity)
        {
            return objects.get<TagComponent>(entity).tag == marker.tag;
        });
        if (found == objects.end())
        {
            if (engine.IsPlaying() && !engine.IsSceneLoading())
            {
                Warn("World label target is missing: " + marker.tag);
            }
            continue;
        }

        const auto position = objects.get<TransformComponent>(*found).position + glm::vec3(0, marker.height, 0);
        const auto projected = mRenderer.ProjectScenePoint(position);
        if (!projected)
        {
            continue;
        }
        const auto& label = marker.text.Get(mActiveLocale);
        const float width = font->CalcTextSizeA(fontSize, FLT_MAX, 0, label.c_str()).x;
        ImVec2 text{projected->x - width * 0.5f, projected->y - fontSize};
        Bounds badge{{text.x - 5 * scale, text.y - 3 * scale},
            {text.x + width + 5 * scale, text.y + fontSize + 3 * scale}};
        const auto overlaps = [&](const Bounds& other)
        {
            return badge.min.x < other.max.x && badge.max.x > other.min.x &&
                badge.min.y < other.max.y && badge.max.y > other.min.y;
        };
        while (std::any_of(badges.begin(), badges.end(), overlaps))
        {
            const float shift = fontSize + 8 * scale;
            badge.min.y -= shift;
            badge.max.y -= shift;
            text.y -= shift;
        }
        if (badge.min.x < 0 || badge.min.y < 0 || badge.max.x > size.x || badge.max.y > size.y)
        {
            continue;
        }
        badges.push_back(badge);
        if (badge.max.y < projected->y)
        {
            draw.AddLine({projected->x, badge.max.y}, {projected->x, projected->y}, TextColor, scale);
        }
        draw.AddRectFilled(badge.min, badge.max, PanelColor, 4 * scale);
        draw.AddText(font, fontSize, text, TextColor, label.c_str());
    }
}

void GameUI::Draw(Engine& engine, int width, int height)
{
    if (width <= 0 || height <= 0)
    {
        return;
    }

    auto* previousContext = ImGui::GetCurrentContext();
    ImGui::SetCurrentContext(mDrawContext);
    const ImVec2 size(static_cast<float>(width), static_cast<float>(height));
    ImGui::GetIO().DisplaySize = size;
    ImGui_ImplDX12_NewFrame();
    ImGui::NewFrame();
    auto& draw = *ImGui::GetBackgroundDrawList();
    const auto font = ImGui::GetFont();
    const float scale = std::min({size.x / 800.0f, size.y / 600.0f, 1.65f});
    const float gap = Padding * scale;
    const auto now = std::chrono::steady_clock::now();
    mButtons.clear();

    if (!engine.IsSceneLoading() && mCameraEntity != entt::null)
    {
        DrawMarkers(draw, engine, size, scale);
    }

    for (const auto& entry : mStack)
    {
        const float opacity = entry.Opacity(now);
        if (&entry != &mStack.front())
        {
            draw.AddRectFilled({0, 0}, size, WithOpacity(IM_COL32(4, 10, 15, 135), opacity));
        }
        const bool active = &entry == &mStack.back();
        const bool interactive = active && entry.phase == ScreenPhase::Open;
        size_t focusIndex = 0;
        for (const auto& panel : entry.screen->panels)
        {
            const float panelWidth = panel.width * scale;
            const float panelHeight = (RowHeight * panel.widgets.size() + 2 * Padding) * scale;
            ImVec2 topLeft{gap, gap};
            if (panel.anchor == "center")
            {
                topLeft = {(size.x - panelWidth) / 2, (size.y - panelHeight) / 2};
            }
            else if (panel.anchor == "topRight")
            {
                topLeft.x = size.x - panelWidth - gap;
            }
            else if (panel.anchor == "bottomLeft")
            {
                topLeft.y = size.y - panelHeight - gap;
            }
            topLeft.y += (1.0f - opacity) * TransitionOffset * scale;
            draw.AddRectFilled(topLeft, {topLeft.x + panelWidth, topLeft.y + panelHeight},
                WithOpacity(PanelColor, opacity), 8 * scale);
            float row = topLeft.y + gap;
            for (const auto& widget : panel.widgets)
            {
                const Bounds bounds{{topLeft.x + gap, row},
                    {topLeft.x + panelWidth - gap, row + (RowHeight - 3) * scale}};
                if (!widget.action.empty())
                {
                    const bool focused = active && focusIndex == entry.focusIndex;
                    const bool hovered = interactive && bounds.Contains(mPointer);
                    const auto buttonColor = hovered || focused ? IM_COL32(45, 98, 91, 255) : IM_COL32(31, 53, 63, 255);
                    draw.AddRectFilled(bounds.min, bounds.max,
                        WithOpacity(buttonColor, opacity), 4 * scale);
                    if (focused)
                    {
                        draw.AddRect(bounds.min, bounds.max, WithOpacity(AccentColor, opacity), 4 * scale, 2 * scale);
                    }
                    if (interactive)
                    {
                        mButtons.push_back({bounds, focusIndex});
                    }
                    ++focusIndex;
                }

                const ImVec4 clip{bounds.min.x, bounds.min.y, bounds.max.x, bounds.max.y};
                float textSize = 17 * scale;
                const float textWidth = font->CalcTextSizeA(textSize, FLT_MAX, 0, widget.display.c_str()).x;
                const float availableWidth = bounds.max.x - bounds.min.x - 10 * scale;
                if (textWidth > availableWidth)
                {
                    textSize *= availableWidth / textWidth;
                }
                draw.AddText(font, textSize, {bounds.min.x + 5 * scale, row + (RowHeight * scale - textSize) / 2},
                    WithOpacity(widget.binding.empty() ? TextColor : AccentColor, opacity),
                    widget.display.c_str(), nullptr, 0, &clip);
                row += RowHeight * scale;
            }
        }
    }

    const auto& diagnostic = mReloadError.empty() ? mDiagnostic : mReloadError;
    if (!diagnostic.empty())
    {
        const float width = std::min(size.x - 2 * gap, 680 * scale);
        const float wrapWidth = width - 2 * gap;
        const float fontSize = 14 * scale;
        const float height = font->CalcTextSizeA(fontSize, FLT_MAX, wrapWidth, diagnostic.c_str()).y;
        const ImVec2 origin{(size.x - width) / 2, 112 * scale};
        draw.AddRectFilled(origin, {origin.x + width, origin.y + height + 2 * gap}, PanelColor, 4 * scale);
        draw.AddText(font, fontSize, {origin.x + gap, origin.y + gap}, IM_COL32(255, 202, 120, 255),
            diagnostic.c_str(), nullptr, wrapWidth);
    }

    ImGui::Render();
    const auto bindings = mRenderer.GetImGuiBindings();
    ID3D12DescriptorHeap* heaps[] = {mHeap.Get()};
    bindings.CommandList->SetDescriptorHeaps(1, heaps);
    ImGui_ImplDX12_RenderDrawData(ImGui::GetDrawData(), bindings.CommandList);
    ImGui::SetCurrentContext(previousContext);
}
