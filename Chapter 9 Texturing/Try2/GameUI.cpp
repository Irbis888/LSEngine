#include "GameUI.h"
#include "AssetPaths.h"
#include "Engine.h"

#include <WindowsX.h>
#include <imgui_impl_dx12.h>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <cmath>
#include <fstream>
#include <iostream>

namespace
{
    constexpr ImU32 PanelColor = IM_COL32(13, 23, 30, 240);
    constexpr ImU32 TextColor = IM_COL32(240, 246, 248, 255);
    constexpr ImU32 AccentColor = IM_COL32(111, 226, 190, 255);
    constexpr float RowHeight = 32.0f;
    constexpr float Padding = 12.0f;
}

GameUI::GameUI(const std::filesystem::path& path, D3DRenderAdapter& renderer)
    : mRenderer(renderer)
{
    try
    {
        Load(path);
    }
    catch (const std::exception& error)
    {
        Warn("Cannot load game UI " + AssetPaths::ToUtf8(path.filename()) + ": " + error.what());
        mStack.clear();
        mSubscriptions.clear();
        mScreens.clear();
        mMarkers.clear();
        mStack.push_back(&mScreens["hud"]);
    }

    const auto bindings = renderer.GetImGuiBindings();
    const D3D12_DESCRIPTOR_HEAP_DESC heapDesc{D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, 1,
        D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE, 0};
    ThrowIfFailed(bindings.Device->CreateDescriptorHeap(&heapDesc, IID_PPV_ARGS(&mHeap)));

    mDrawContext = ImGui::CreateContext();
    ImGui::GetIO().IniFilename = nullptr;
    ImGui::GetIO().Fonts->AddFontDefaultVector();
    ImGui_ImplDX12_InitInfo info;
    info.Device = bindings.Device;
    info.CommandQueue = bindings.CommandQueue;
    info.NumFramesInFlight = bindings.NumFramesInFlight;
    info.RTVFormat = bindings.RtvFormat;
    info.DSVFormat = bindings.DsvFormat;
    info.SrvDescriptorHeap = mHeap.Get();
    info.LegacySingleSrvCpuDescriptor = mHeap->GetCPUDescriptorHandleForHeapStart();
    info.LegacySingleSrvGpuDescriptor = mHeap->GetGPUDescriptorHandleForHeapStart();
    ImGui_ImplDX12_Init(&info);
    ImGui::SetCurrentContext(nullptr);

    Publish("cameraAngle", "Center");
    Publish("cameraZoom", "Standard");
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

void GameUI::Load(const std::filesystem::path& path)
{
    std::ifstream file(path);
    if (!file)
    {
        throw std::runtime_error("file is missing");
    }

    const auto document = nlohmann::json::parse(file);
    const auto& templates = document.at("templates");
    for (const auto& key : document.at("bindings"))
    {
        mValues.try_emplace(key.get<std::string>());
    }

    const auto& screens = document.at("screens");
    std::unordered_set<std::string> ids;
    for (const auto& [id, source] : screens.items())
    {
        auto& screen = mScreens[id];
        for (const auto& panelSource : source.at("panels"))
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
            for (const auto& widgetSource : panelSource.at("widgets"))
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
                widget.text = widgetData.value("text", "");
                if (widget.text.empty())
                {
                    widget.text = "[Missing text: " + widget.id + "]";
                    Warn(widget.text);
                }
                widget.binding = widgetData.value("binding", "");
                widget.display = widget.text;
                if (widgetData.value("kind", "label") == "button")
                {
                    widget.action = widgetData.value("action", "");
                    const bool knownAction = widget.action == "back" || widget.action == "exit" ||
                        widget.action == "orbit" || widget.action == "zoom" ||
                        (widget.action.starts_with("push:") && screens.contains(widget.action.substr(5)));
                    if (!knownAction)
                    {
                        Warn("Invalid action for widget " + widget.id + ": " + widget.action);
                        widget.display += " [Unavailable]";
                        widget.action.clear();
                    }
                }
            }
        }
    }

    if (!mScreens.contains("hud") || !mScreens.contains("pause"))
    {
        throw std::runtime_error("expected screens hud and pause");
    }
    for (auto& [id, screen] : mScreens)
    {
        for (auto& panel : screen.panels)
        {
            for (auto& widget : panel.widgets)
            {
                if (widget.binding.empty())
                {
                    continue;
                }
                const auto value = mValues.find(widget.binding);
                if (value == mValues.end())
                {
                    widget.ValueChanged("[Missing binding]");
                    Warn("Unknown binding " + widget.binding + " for widget " + widget.id);
                    continue;
                }

                // Screens own their widgets for the session, including while hidden.
                widget.ValueChanged(value->second.data);
                mSubscriptions.emplace_back(entt::sink{value->second.changed}.connect<&Widget::ValueChanged>(widget));
            }
        }
    }

    for (const auto& source : document.at("markers"))
    {
        auto marker = templates.at(source.at("template").get<std::string>());
        marker.update(source);
        const auto tag = marker.at("tag").get<std::string>();
        const auto label = marker.value("text", "[Missing label: " + tag + "]");
        if (!marker.contains("text") || label.empty())
        {
            Warn("Missing marker text for " + tag);
        }
        mMarkers.push_back({tag, label.empty() ? "[Missing label]" : label, marker.at("height").get<float>()});
    }
    mStack.push_back(&mScreens.at("hud"));
}

void GameUI::Widget::ValueChanged(const std::string& value)
{
    display = text + "   " + value;
}

void GameUI::Publish(std::string_view key, std::string value)
{
    const auto found = mValues.find(key);
    if (found != mValues.end() && found->second.data != value)
    {
        found->second.data = std::move(value);
        found->second.changed.publish(found->second.data);
    }
}

bool GameUI::Bounds::Contains(ImVec2 point) const
{
    return point.x >= min.x && point.x < max.x && point.y >= min.y && point.y < max.y;
}

void GameUI::StepCamera(int direction)
{
    mCameraAngle = (mCameraAngle + direction + 3) % 3;
    mCameraDirty = true;
    constexpr const char* names[] = {"Center", "Right", "Left"};
    Publish("cameraAngle", names[mCameraAngle]);
}

void GameUI::Activate(const std::string& action)
{
    if (action.starts_with("push:"))
    {
        const auto& nextScreen = mScreens.at(action.substr(5));
        if (std::find(mStack.begin(), mStack.end(), &nextScreen) == mStack.end())
        {
            mStack.push_back(&nextScreen);
            mButtons.clear();
            mFocusedButton.clear();
        }
    }
    else if (action == "back" && IsModal())
    {
        mStack.pop_back();
        mButtons.clear();
        mFocusedButton.clear();
    }
    else if (action == "orbit")
    {
        StepCamera(1);
    }
    else if (action == "zoom")
    {
        mWideView = !mWideView;
        mCameraDirty = true;
        Publish("cameraZoom", mWideView ? "Wide" : "Standard");
    }
    else if (action == "exit")
    {
        PostQuitMessage(0);
    }
}

bool GameUI::RouteInput(HWND window, UINT message, WPARAM key, LPARAM coordinates, InputState& gameInput)
{
    if (message == WM_KILLFOCUS || message == WM_CAPTURECHANGED)
    {
        mPressedButton.clear();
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
        mPressedButton.clear();
        if (GetCapture() == window)
        {
            ReleaseCapture();
        }
        return false;
    }

    const bool wasModal = IsModal();
    if (message >= WM_KEYFIRST && message <= WM_KEYLAST)
    {
        if (message == WM_KEYDOWN && !(coordinates & 0x40000000))
        {
            if (key == VK_ESCAPE)
            {
                if (wasModal)
                {
                    Activate("back");
                }
                else if (mScreens.contains("pause"))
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
            if (wasModal && !mButtons.empty() && (key == VK_TAB || key == VK_RETURN || key == VK_SPACE))
            {
                const auto focused = std::find_if(mButtons.begin(), mButtons.end(), [&](const Button& button)
                {
                    return button.id == mFocusedButton;
                });
                if (key == VK_TAB)
                {
                    const auto next = focused == mButtons.end() ? mButtons.begin() : std::next(focused);
                    mFocusedButton = (next == mButtons.end() ? mButtons.front() : *next).id;
                }
                else if (focused != mButtons.end())
                {
                    const auto action = focused->action;
                    Activate(action);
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
        return wasModal || key == VK_ESCAPE || key == 'Q' || key == 'E' ||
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
                    mPressedButton = button.id;
                    SetCapture(window);
                    return true;
                }
            }
        }
        else if (message == WM_LBUTTONUP && !mPressedButton.empty())
        {
            const auto clicked = std::find_if(mButtons.begin(), mButtons.end(), [&](const Button& button)
            {
                return button.id == mPressedButton && button.bounds.Contains(mPointer);
            });
            if (clicked != mButtons.end())
            {
                const auto action = clicked->action;
                Activate(action);
            }
            mPressedButton.clear();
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
    if (camera != mCameraEntity)
    {
        mCameraEntity = camera;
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
    badges.reserve(mMarkers.size());
    for (const auto& marker : mMarkers)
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
        const float width = font->CalcTextSizeA(fontSize, FLT_MAX, 0, marker.text.c_str()).x;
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
        draw.AddText(font, fontSize, text, TextColor, marker.text.c_str());
    }
}

void GameUI::Draw(Engine& engine, int width, int height)
{
    if (width <= 0 || height <= 0)
    {
        return;
    }

    ImGui::SetCurrentContext(mDrawContext);
    const ImVec2 size(static_cast<float>(width), static_cast<float>(height));
    ImGui::GetIO().DisplaySize = size;
    ImGui_ImplDX12_NewFrame();
    ImGui::NewFrame();
    auto& draw = *ImGui::GetBackgroundDrawList();
    const auto font = ImGui::GetFont();
    const float scale = std::min({size.x / 800.0f, size.y / 600.0f, 1.65f});
    const float gap = Padding * scale;
    mButtons.clear();

    if (!engine.IsSceneLoading() && mCameraEntity != entt::null)
    {
        DrawMarkers(draw, engine, size, scale);
    }

    for (const auto* screen : mStack)
    {
        if (screen != mStack.front())
        {
            draw.AddRectFilled({0, 0}, size, IM_COL32(4, 10, 15, 135));
        }
        for (const auto& panel : screen->panels)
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
            draw.AddRectFilled(topLeft, {topLeft.x + panelWidth, topLeft.y + panelHeight}, PanelColor, 8 * scale);
            float row = topLeft.y + gap;
            for (const auto& widget : panel.widgets)
            {
                const Bounds bounds{{topLeft.x + gap, row},
                    {topLeft.x + panelWidth - gap, row + (RowHeight - 3) * scale}};
                if (!widget.action.empty())
                {
                    const bool active = screen == mStack.back();
                    const bool highlighted = active && (bounds.Contains(mPointer) || widget.id == mFocusedButton);
                    draw.AddRectFilled(bounds.min, bounds.max,
                        highlighted ? IM_COL32(45, 98, 91, 255) : IM_COL32(31, 53, 63, 255), 4 * scale);
                    if (active)
                    {
                        mButtons.push_back({bounds, widget.id, widget.action});
                    }
                }

                const ImVec4 clip{bounds.min.x, bounds.min.y, bounds.max.x, bounds.max.y};
                draw.AddText(font, 17 * scale, {bounds.min.x + 5 * scale, row + 5 * scale},
                    widget.binding.empty() ? TextColor : AccentColor, widget.display.c_str(), nullptr, 0, &clip);
                row += RowHeight * scale;
            }
        }
    }

    if (!mDiagnostic.empty())
    {
        draw.AddRectFilled({0, size.y * 0.49f - gap}, {size.x, size.y * 0.49f + 3 * gap}, PanelColor);
        draw.AddText(font, 13 * scale, {gap, size.y * 0.49f - gap}, IM_COL32(255, 202, 120, 255),
            mDiagnostic.c_str(), nullptr, size.x - 2 * gap);
    }

    ImGui::Render();
    const auto bindings = mRenderer.GetImGuiBindings();
    ID3D12DescriptorHeap* heaps[] = {mHeap.Get()};
    bindings.CommandList->SetDescriptorHeaps(1, heaps);
    ImGui_ImplDX12_RenderDrawData(ImGui::GetDrawData(), bindings.CommandList);
    ImGui::SetCurrentContext(nullptr);
}
