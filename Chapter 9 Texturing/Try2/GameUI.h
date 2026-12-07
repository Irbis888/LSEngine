#pragma once

#include "D3DRenderAdapter.h"
#include <imgui.h>
#include <map>

class Engine;

class GameUI
{
public:
    GameUI(const std::filesystem::path& path, D3DRenderAdapter& renderer);
    ~GameUI();

    bool IsModal() const { return mStack.size() > 1; }
    bool RouteInput(HWND window, UINT message, WPARAM key, LPARAM coordinates, InputState& gameInput);
    void Publish(std::string_view key, std::string value);
    void ApplyCamera(Engine& engine);
    void Draw(Engine& engine, int width, int height);

private:
    struct Bounds
    {
        ImVec2 min;
        ImVec2 max;
        bool Contains(ImVec2 point) const;
    };

    struct LocalizedText
    {
        std::string english;
        std::string russian;
        const std::string& Get(bool russianSelected) const;
    };

    struct Widget
    {
        std::string id;
        LocalizedText text;
        std::string label;
        std::string binding;
        std::string action;
        std::string value;
        std::string display;
        bool disabled = false;
        void SetLanguage(bool russianSelected);
        void ValueChanged(const std::string& newValue);
    };

    struct Panel
    {
        std::string anchor;
        float width = 0;
        std::vector<Widget> widgets;
    };

    struct Screen
    {
        std::vector<Panel> panels;
        std::vector<const Widget*> focusOrder;
    };

    struct ScreenEntry
    {
        const Screen* screen = nullptr;
        size_t focusIndex = 0;
    };

    struct Marker
    {
        std::string tag;
        LocalizedText text;
        float height = 0;
    };

    struct Value
    {
        std::string data = "--";
        entt::sigh<void(const std::string&)> changed;
    };

    struct Button
    {
        Bounds bounds;
        size_t focusIndex = 0;
    };

    void Load(const std::filesystem::path& path);
    void Activate(const std::string& action);
    void StepCamera(int direction);
    void RefreshSettingsValues();
    void ToggleLanguage();
    std::string Translate(std::string_view key, const char* fallback) const;
    void Warn(const std::string& message);
    void DrawMarkers(ImDrawList& draw, Engine& engine, ImVec2 size, float scale);

    D3DRenderAdapter& mRenderer;
    ComPtr<ID3D12DescriptorHeap> mHeap;
    std::vector<UINT> mFreeDescriptors;
    UINT mDescriptorSize = 0;
    ImGuiContext* mDrawContext = nullptr;
    std::map<std::string, Screen> mScreens;
    std::vector<Marker> mMarkers;
    std::vector<ScreenEntry> mStack;
    std::map<std::string, Value, std::less<>> mValues;
    std::map<std::string, LocalizedText, std::less<>> mStrings;
    std::vector<entt::scoped_connection> mSubscriptions;
    std::unordered_set<std::string> mWarnings;
    std::string mDiagnostic;
    std::vector<Button> mButtons;
    ImVec2 mPointer{-1, -1};
    std::optional<size_t> mPressedButton;
    bool mRussianSelected = false;
    bool mCameraDirty = true;
    int mCameraAngle = 0;
    bool mWideView = false;
    entt::entity mCameraEntity = entt::null;
    TransformComponent mBaseCamera{};
    float mBaseFov = 0;
};
