#pragma once

#include "Commons.h"
#include <array>
#include <unordered_map>

class Engine;
struct ImDrawList;
struct ImFont;

struct CanvasComponent
{
    glm::vec2 referenceSize{1280, 720};
};

struct RectTransformComponent
{
    std::string id;
    std::string parent;
    glm::vec2 position{0};
    glm::vec2 size{160, 48};
    glm::vec2 scale{1};
    glm::vec2 pivot{0.5f};
    glm::vec2 anchorMin{0.5f};
    glm::vec2 anchorMax{0.5f};
    float rotation = 0;
    int order = 0;
    bool visible = true;
    bool blocksRaycast = false;
};

struct UIVisual
{
    std::string texture;
    glm::vec4 color{1};
};

struct UIImageComponent
{
    UIVisual visual;
    glm::vec2 uvMin{0};
    glm::vec2 uvMax{1};
};

struct UITextComponent
{
    std::string text = "Text";
    std::string font;
    float fontSize = 24;
    glm::vec4 color{1};
    glm::vec2 alignment{0.5f};
};

enum class UIButtonState { Normal, Hover, Pressed, Disabled };

struct UIButtonComponent
{
    bool interactable = true;
    std::array<UIVisual, 4> states{{
        {"", {0.24f, 0.3f, 0.4f, 1}},
        {"", {0.34f, 0.45f, 0.6f, 1}},
        {"", {0.14f, 0.2f, 0.3f, 1}},
        {"", {0.25f, 0.25f, 0.25f, 0.5f}}
    }};
    UIButtonState state = UIButtonState::Normal;
};

namespace SceneUI
{
    struct Element
    {
        entt::entity entity = entt::null;
        glm::mat3 transform{1};
        glm::vec2 size{0};
        glm::vec2 Point(glm::vec2 local) const;
        bool Contains(glm::vec2 point) const;
    };

    std::vector<Element> Layout(const entt::registry& registry, glm::vec2 viewportSize);
    entt::entity HitTest(const entt::registry& registry, const std::vector<Element>& layout, glm::vec2 point);

    class Pointer
    {
    public:
        bool Update(Engine& engine, glm::vec2 viewportSize, glm::vec2 point, bool down, bool up, bool held);
        void Cancel(Engine& engine);
        bool Captured() const { return mPressed != entt::null; }
    private:
        uint64_t mGeneration = 0;
        entt::entity mPressed = entt::null;
        bool mClickEligible = false;
    };

    class Renderer
    {
    public:
        void PrepareFonts(Engine& engine);
        void Draw(Engine& engine, ImDrawList& draw, glm::vec2 origin, glm::vec2 viewportSize);
    private:
        std::unordered_map<std::string, ImFont*> mFonts;
        std::unordered_map<std::string, TextureID> mTextures;
        std::string mAssetRoot;
    };
}
