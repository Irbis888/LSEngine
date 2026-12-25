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
    bool pauseMenu = false;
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
    entt::entity previewEntity = entt::null;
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
    enum class LayoutMode
    {
        Edit,
        Playing,
        Paused
    };

    struct Element
    {
        entt::entity entity = entt::null;
        glm::mat3 transform{1};
        glm::vec2 size{0};
        bool pauseMenu = false;
        glm::vec2 Point(glm::vec2 local) const;
        bool Contains(glm::vec2 point) const;
    };

    std::vector<Element> Layout(const entt::registry& registry, glm::vec2 viewportSize, LayoutMode mode = LayoutMode::Edit);
    // Shared ID resolution: ambiguous IDs cannot be used as parents.
    inline std::unordered_map<std::string, entt::entity> IndexRectIds(const entt::registry& registry)
    {
        std::unordered_map<std::string, entt::entity> ids;
        const auto rectangles = registry.view<const RectTransformComponent>();
        for (const auto entity : rectangles)
        {
            const auto& rect = rectangles.get<const RectTransformComponent>(entity);
            if (!rect.id.empty() && !ids.emplace(rect.id, entity).second)
            {
                ids[rect.id] = entt::null;
            }
        }
        return ids;
    }

    inline bool HasPauseMenu(const entt::registry& registry)
    {
        const auto rectangles = registry.view<const RectTransformComponent>();
        const auto ids = IndexRectIds(registry);
        for (const auto entity : rectangles)
        {
            const auto* rect = &rectangles.get<const RectTransformComponent>(entity);
            if (!rect->pauseMenu)
            {
                continue;
            }
            // A visible group must have a valid, acyclic path to a viewport root.
            for (size_t depth = 0; depth <= ids.size(); ++depth)
            {
                if (!rect->visible)
                {
                    break;
                }
                if (rect->parent.empty())
                {
                    return true;
                }
                const auto parent = ids.find(rect->parent);
                if (parent == ids.end() || parent->second == entt::null)
                {
                    break;
                }
                rect = &rectangles.get<const RectTransformComponent>(parent->second);
            }
        }
        return false;
    }

    entt::entity HitTest(const entt::registry& registry, const std::vector<Element>& layout, glm::vec2 point,
        bool pauseOnly = false);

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
        void RenderCharacterPreview(Engine& engine);
    private:
        entt::entity mPreviewEntity = entt::null;
        std::unordered_map<std::string, ImFont*> mFonts;
        std::unordered_map<std::string, TextureID> mTextures;
        std::string mAssetRoot;
    };
}
