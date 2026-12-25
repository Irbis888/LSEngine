#pragma once

#include "D3DRenderAdapter.h"
#include <imgui.h>
#include <chrono>
#include <map>

class Engine;

class GameUI
{
public:
    GameUI(const std::filesystem::path& path, D3DRenderAdapter& renderer);
    ~GameUI();

    bool IsModal() const { return mStack.size() > 1; }
    bool SetPaused(bool paused);
    bool RouteInput(HWND window, UINT message, WPARAM key, LPARAM coordinates, InputState& gameInput);
    void Publish(std::string_view key, std::string value);
    void ApplyCamera(Engine& engine);
    void Tick(bool hotReloadEnabled);
    void Draw(Engine& engine, int width, int height);

private:
    struct Bounds
    {
        ImVec2 min;
        ImVec2 max;
        bool Contains(ImVec2 point) const;
    };

    static constexpr char DefaultLocale[] = "en";

    struct LocalizedText
    {
        std::map<std::string, std::string, std::less<>> translations;
        const std::string& Get(std::string_view locale) const;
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
        void SetLanguage(std::string_view locale);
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
        std::chrono::milliseconds transitionDuration{180};
    };

    enum class ScreenPhase
    {
        Entering,
        Open,
        Exiting
    };

    struct ScreenEntry
    {
        std::string id;
        const Screen* screen = nullptr;
        size_t focusIndex = 0;
        ScreenPhase phase = ScreenPhase::Open;
        std::chrono::steady_clock::time_point transitionStart;

        float Opacity(std::chrono::steady_clock::time_point now) const;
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

    struct Layout
    {
        std::vector<std::string> locales{ DefaultLocale, "ru" };
        std::map<std::string, Screen, std::less<>> screens;
        std::vector<Marker> markers;
        std::map<std::string, Value, std::less<>> values;
        std::map<std::string, LocalizedText, std::less<>> strings;
        std::vector<std::string> warnings;
        std::vector<entt::scoped_connection> subscriptions;
    };

    struct Button
    {
        Bounds bounds;
        size_t focusIndex = 0;
    };

    std::unique_ptr<Layout> ParseLayout(const std::string& source) const;
    void ReloadFromDisk();
    void InstallLayout(std::unique_ptr<Layout> layout);
    void Activate(const std::string& action);
    void StepCamera(int direction);
    void RefreshSettingsValues();
    void CycleLanguage();
    void SetLocale(std::string locale);
    std::string Translate(std::string_view key, const char* fallback) const;
    void Warn(const std::string& message);
    void DrawMarkers(ImDrawList& draw, Engine& engine, ImVec2 size, float scale);

    D3DRenderAdapter& mRenderer;
    ComPtr<ID3D12DescriptorHeap> mHeap;
    std::vector<UINT> mFreeDescriptors;
    UINT mDescriptorSize = 0;
    ImGuiContext* mDrawContext = nullptr;
    std::filesystem::path mLayoutPath;
    std::optional<std::string> mLastSource;
    std::chrono::steady_clock::time_point mNextReloadCheck;
    std::unique_ptr<Layout> mLayout;
    std::vector<ScreenEntry> mStack;
    std::map<std::string, std::string, std::less<>> mPublishedValues;
    std::unordered_set<std::string> mWarnings;
    std::string mDiagnostic;
    std::string mReloadError;
    bool mHasValidLayout = false;
    std::vector<Button> mButtons;
    ImVec2 mPointer{-1, -1};
    std::optional<size_t> mPressedButton;
    std::string mActiveLocale = DefaultLocale;
    bool mCameraDirty = true;
    int mCameraAngle = 0;
    bool mWideView = false;
    entt::entity mCameraEntity = entt::null;
    uint64_t mCameraSceneGeneration = 0;
    TransformComponent mBaseCamera{};
    float mBaseFov = 0;
};
