#include "SceneUI.h"
#include "Engine.h"
#include "AssetPaths.h"
#include "Animation.h"
#include "ScriptSystem.h"
#include <imgui.h>
#include <algorithm>
#include <cmath>
#include <functional>

namespace
{
    glm::mat3 Translation(glm::vec2 offset)
    {
        glm::mat3 result(1);
        result[2] = glm::vec3(offset, 1);
        return result;
    }

    glm::mat3 Scale(glm::vec2 scale)
    {
        glm::mat3 result(1);
        result[0][0] = scale.x;
        result[1][1] = scale.y;
        return result;
    }

    glm::mat3 Rotation(float degrees)
    {
        const float radians = glm::radians(degrees);
        const float cosine = std::cos(radians);
        const float sine = std::sin(radians);
        return glm::mat3(cosine, sine, 0, -sine, cosine, 0, 0, 0, 1);
    }

    ImVec2 ToImVec(glm::vec2 point)
    {
        return {point.x, point.y};
    }

    ImU32 ToColor(glm::vec4 color)
    {
        return ImGui::ColorConvertFloat4ToU32({color.r, color.g, color.b, color.a});
    }
}

glm::vec2 SceneUI::Element::Point(glm::vec2 local) const
{
    return glm::vec2(transform * glm::vec3(local, 1));
}

bool SceneUI::Element::Contains(glm::vec2 point) const
{
    if (std::abs(glm::determinant(transform)) < 0.000001f || size.x <= 0 || size.y <= 0)
    {
        return false;
    }
    const glm::vec2 local = glm::vec2(glm::inverse(transform) * glm::vec3(point, 1));
    return local.x >= 0 && local.y >= 0 && local.x < size.x && local.y < size.y;
}

std::vector<SceneUI::Element> SceneUI::Layout(const entt::registry& registry, glm::vec2 viewportSize, LayoutMode mode)
{
    std::vector<Element> result;
    if (viewportSize.x <= 0 || viewportSize.y <= 0)
    {
        return result;
    }
    const auto ids = IndexRectIds(registry);
    std::unordered_map<entt::entity, std::vector<entt::entity>> children;
    const auto rectangles = registry.view<const RectTransformComponent>();
    for (const auto entity : rectangles)
    {
        const auto& rect = rectangles.get<const RectTransformComponent>(entity);
        if (rect.parent.empty())
        {
            children[entt::null].push_back(entity);
        }
        else if (const auto parent = ids.find(rect.parent); parent != ids.end() && parent->second != entt::null)
        {
            children[parent->second].push_back(entity);
        }
    }
    for (auto& [parent, siblings] : children)
    {
        std::sort(siblings.begin(), siblings.end(), [&](entt::entity first, entt::entity second)
        {
            const auto& firstRect = rectangles.get<const RectTransformComponent>(first);
            const auto& secondRect = rectangles.get<const RectTransformComponent>(second);
            if (firstRect.order != secondRect.order)
            {
                return firstRect.order < secondRect.order;
            }
            if (firstRect.id != secondRect.id)
            {
                return firstRect.id < secondRect.id;
            }
            return entt::to_integral(first) < entt::to_integral(second);
        });
    }
    const auto canvasFrame = [&](glm::vec2 referenceSize)
    {
        referenceSize = glm::max(referenceSize, glm::vec2(1));
        const glm::vec2 ratio = viewportSize / referenceSize;
        const float uniformScale = (std::min)(ratio.x, ratio.y);
        return Element{entt::null, Scale(glm::vec2(uniformScale)), viewportSize / uniformScale};
    };
    std::function<void(entt::entity, const Element&)> visit = [&](entt::entity entity, const Element& parent)
    {
        const auto& rect = rectangles.get<const RectTransformComponent>(entity);
        const bool pauseMenu = parent.pauseMenu || rect.pauseMenu;
        if (!rect.visible || (pauseMenu && mode == LayoutMode::Playing))
        {
            return;
        }
        Element element;
        if (const auto* canvas = registry.try_get<CanvasComponent>(entity); canvas && rect.parent.empty())
        {
            element = canvasFrame(canvas->referenceSize);
        }
        else
        {
            const glm::vec2 anchorMin = parent.size * rect.anchorMin;
            const glm::vec2 anchorSpan = parent.size * (rect.anchorMax - rect.anchorMin);
            element.size = glm::max(glm::vec2(0), anchorSpan + rect.size);
            const glm::vec2 offset = anchorMin + anchorSpan * rect.pivot + rect.position;
            element.transform = parent.transform * Translation(offset) * Rotation(rect.rotation) *
                Scale(rect.scale) * Translation(-rect.pivot * element.size);
        }
        element.entity = entity;
        element.pauseMenu = pauseMenu;
        result.push_back(element);
        if (const auto found = children.find(entity); found != children.end())
        {
            for (const auto child : found->second)
            {
                visit(child, element);
            }
        }
    };
    const auto root = canvasFrame({1280, 720});
    for (const auto entity : children[entt::null])
    {
        visit(entity, root);
    }
    // Keep the hierarchy's transforms and internal order, but draw modal groups over all HUD elements.
    std::stable_partition(result.begin(), result.end(), [](const Element& element)
    {
        return !element.pauseMenu;
    });
    return result;
}

entt::entity SceneUI::HitTest(const entt::registry& registry, const std::vector<Element>& layout, glm::vec2 point,
    bool pauseOnly)
{
    for (auto iterator = layout.rbegin(); iterator != layout.rend(); ++iterator)
    {
        if (pauseOnly && !iterator->pauseMenu)
        {
            continue;
        }
        const auto& rect = registry.get<RectTransformComponent>(iterator->entity);
        if ((rect.blocksRaycast || registry.all_of<UIButtonComponent>(iterator->entity)) && iterator->Contains(point))
        {
            return iterator->entity;
        }
    }
    return entt::null;
}

bool SceneUI::Pointer::Update(Engine& engine, glm::vec2 viewportSize, glm::vec2 point, bool down, bool up, bool held)
{
    if (mGeneration != engine.GetGameplayInputGeneration() || !engine.IsPlaying() ||
        engine.IsSceneLoading() || engine.IsQuitRequested())
    {
        Cancel(engine);
        mGeneration = engine.GetGameplayInputGeneration();
    }
    const bool modal = engine.IsScenePauseMenuOpen();
    if (engine.IsGameplayPaused() && !modal)
    {
        Cancel(engine);
        return true;
    }
    if (!engine.IsPlaying() || engine.IsSceneLoading() || engine.IsQuitRequested())
    {
        return modal || engine.IsQuitRequested();
    }
    auto& registry = engine.GetRegistry();
    const auto layout = Layout(registry, viewportSize, modal ? LayoutMode::Paused : LayoutMode::Playing);
    const bool inside = point.x >= 0 && point.y >= 0 && point.x < viewportSize.x && point.y < viewportSize.y;
    const auto target = inside ? HitTest(registry, layout, point, modal) : entt::null;
    const auto rectangleIds = SceneUI::IndexRectIds(registry);
    const auto icon = rectangleIds.find("HUD.RitualKnife.Icon");
    const auto tooltip = rectangleIds.find("HUD.RitualKnife.Tooltip");
    if (icon != rectangleIds.end() && tooltip != rectangleIds.end() &&
        tooltip->second != entt::null)
    {
        auto& tooltipRectangle = registry.get<RectTransformComponent>(tooltip->second);
        tooltipRectangle.visible = icon->second != entt::null && target == icon->second;
    }
    const auto previousCapture = mPressed;
    const auto isButton = [&](entt::entity entity)
    {
        const auto* button = registry.valid(entity) ? registry.try_get<UIButtonComponent>(entity) : nullptr;
        return button && button->interactable;
    };
    if (down && target != entt::null)
    {
        mPressed = target;
        mClickEligible = isButton(target);
    }
    if (mPressed != entt::null && (!isButton(mPressed) ||
        std::none_of(layout.begin(), layout.end(), [&](const Element& element)
        {
            return element.entity == mPressed && (!modal || element.pauseMenu);
        })))
    {
        mClickEligible = false;
    }
    if (up)
    {
        if (mClickEligible && mPressed == target && isButton(target))
        {
            engine.GetScripts().GetRuntime().QueueUiClick(target, modal);
        }
        mPressed = entt::null;
        mClickEligible = false;
    }
    else if (!held)
    {
        mPressed = entt::null;
        mClickEligible = false;
    }
    for (const auto entity : registry.view<UIButtonComponent>())
    {
        auto& button = registry.get<UIButtonComponent>(entity);
        button.state = !button.interactable ? UIButtonState::Disabled : UIButtonState::Normal;
        if (button.interactable && entity == target)
        {
            button.state = mPressed == entity ? UIButtonState::Pressed : UIButtonState::Hover;
        }
    }
    return modal || target != entt::null || previousCapture != entt::null || mPressed != entt::null;
}

void SceneUI::Pointer::Cancel(Engine& engine)
{
    mPressed = entt::null;
    mClickEligible = false;
    auto& registry = engine.GetRegistry();
    for (const auto entity : registry.view<UIButtonComponent>())
    {
        auto& button = registry.get<UIButtonComponent>(entity);
        button.state = button.interactable ? UIButtonState::Normal : UIButtonState::Disabled;
    }
}

void SceneUI::Renderer::PrepareFonts(Engine& engine)
{
    mPreviewEntity = entt::null;
    const auto root = AssetPaths::ToUtf8(engine.GetAssetRoot());
    if (mAssetRoot != root)
    {
        mAssetRoot = root;
        mFonts.clear();
        mTextures.clear();
    }
    for (const auto entity : engine.GetRegistry().view<UITextComponent>())
    {
        const auto& text = engine.GetRegistry().get<UITextComponent>(entity);
        if (text.font.empty() || mFonts.contains(text.font))
        {
            continue;
        }
        const auto path = engine.GetAssetRoot() / AssetPaths::FromUtf8(text.font);
        ImFont* font = nullptr;
        if (AssetPaths::IsInside(engine.GetAssetRoot(), path) && std::filesystem::is_regular_file(path))
        {
            font = ImGui::GetIO().Fonts->AddFontFromFileTTF(
                AssetPaths::ToUtf8(path).c_str(), 24.0f, nullptr,
                ImGui::GetIO().Fonts->GetGlyphRangesCyrillic());
        }
        mFonts.emplace(text.font, font);
    }
}

void SceneUI::Renderer::RenderCharacterPreview(Engine& engine)
{
    const auto& registry = engine.GetRegistry();
    if (!registry.valid(mPreviewEntity))
    {
        return;
    }
    const auto* mesh = registry.try_get<MeshComponent>(mPreviewEntity);
    if (!mesh || !mesh->meshID)
    {
        return;
    }
    MeshPreview preview;
    preview.mesh = mesh->meshID;
    preview.yaw = -0.5f;
    preview.pitch = 0.06f;
    preview.zoom = 0.95f;
    if (const auto* animation = registry.try_get<AnimationComponent>(mPreviewEntity))
    {
        preview.pose = animation->palette;
    }
    engine.GetRenderer().DrawCharacterPreview(preview);
}

void SceneUI::Renderer::Draw(Engine& engine, ImDrawList& draw, glm::vec2 origin, glm::vec2 viewportSize)
{
    const auto& registry = engine.GetRegistry();
    const auto mode = engine.IsScenePauseMenuOpen() ? LayoutMode::Paused :
        (engine.IsPlaying() || engine.IsStandalone()) ? LayoutMode::Playing : LayoutMode::Edit;
    const auto layout = Layout(registry, viewportSize, mode);
    draw.PushClipRect(ToImVec(origin), ToImVec(origin + viewportSize), true);
    for (const auto& element : layout)
    {
        const auto* image = registry.try_get<UIImageComponent>(element.entity);
        const auto& rect = registry.get<RectTransformComponent>(element.entity);
        if (rect.id == "HUD.TacticalPause" && !engine.IsTacticallyPaused())
        {
            continue;
        }
        const auto* button = registry.try_get<UIButtonComponent>(element.entity);
        const auto* text = registry.try_get<UITextComponent>(element.entity);
        const UIVisual* visual = image ? &image->visual : nullptr;
        if (button)
        {
            const auto state = button->interactable ? button->state : UIButtonState::Disabled;
            visual = &button->states[static_cast<size_t>(state)];
        }
        if (visual && visual->color.a > 0)
        {
            const auto topLeft = ToImVec(origin + element.Point({0, 0}));
            const auto topRight = ToImVec(origin + element.Point({element.size.x, 0}));
            const auto bottomRight = ToImVec(origin + element.Point(element.size));
            const auto bottomLeft = ToImVec(origin + element.Point({0, element.size.y}));
            const ImU32 color = ToColor(visual->color);
            uint64_t previewTexture = 0;
            if (image && registry.valid(image->previewEntity) &&
                (mPreviewEntity == entt::null || mPreviewEntity == image->previewEntity))
            {
                const auto* mesh = registry.try_get<MeshComponent>(image->previewEntity);
                if (mesh && mesh->meshID && engine.GetResources().GetMesh(mesh->meshID).state == ResourceState::Ready)
                {
                    previewTexture = engine.GetRenderer().CharacterPreviewTexture();
                    mPreviewEntity = image->previewEntity;
                }
            }
            if (previewTexture)
            {
                draw.AddImageQuad(ImTextureID(previewTexture), topLeft, topRight, bottomRight, bottomLeft,
                    {0, 0}, {1, 0}, {1, 1}, {0, 1}, color);
            }
            else if (visual->texture.empty())
            {
                draw.AddQuadFilled(topLeft, topRight, bottomRight, bottomLeft, color);
            }
            else
            {
                auto iterator = mTextures.find(visual->texture);
                if (iterator == mTextures.end())
                {
                    TextureID texture = 0;
                    try
                    {
                        texture = engine.GetResources().LoadTexture(AssetPaths::FromUtf8(visual->texture).wstring());
                    }
                    catch (const std::exception& error)
                    {
                        std::cerr << "UI texture: " << error.what() << '\n';
                    }
                    iterator = mTextures.emplace(visual->texture, texture).first;
                }
                const auto descriptor = engine.GetRenderer().TexturePreview(iterator->second);
                if (descriptor)
                {
                    const glm::vec2 uvMin = image ? image->uvMin : glm::vec2(0);
                    const glm::vec2 uvMax = image ? image->uvMax : glm::vec2(1);
                    draw.AddImageQuad(ImTextureID(descriptor), topLeft, topRight, bottomRight, bottomLeft,
                        ToImVec(uvMin), {uvMax.x, uvMin.y}, ToImVec(uvMax), {uvMin.x, uvMax.y}, color);
                }
            }
        }
        if (!text || text->text.empty() || text->color.a <= 0)
        {
            continue;
        }
        ImFont* font = ImGui::GetFont();
        if (const auto found = mFonts.find(text->font); found != mFonts.end() && found->second)
        {
            font = found->second;
        }
        const float rasterScale = (std::max)(0.01f, glm::length(glm::vec2(element.transform[1])));
        const float fontSize = glm::clamp(text->fontSize * rasterScale, 1.0f, 256.0f);
        const ImVec2 extent = font->CalcTextSizeA(fontSize, FLT_MAX, 0, text->text.c_str());
        const glm::vec2 local = (element.size - glm::vec2(extent.x, extent.y) / rasterScale) * text->alignment;
        const int firstVertex = draw.VtxBuffer.Size;
        draw.AddText(font, fontSize, ToImVec(origin), ToColor(text->color), text->text.c_str());
        for (int vertex = firstVertex; vertex < draw.VtxBuffer.Size; ++vertex)
        {
            auto& position = draw.VtxBuffer[vertex].pos;
            const glm::vec2 offset = (glm::vec2(position.x, position.y) - origin) / rasterScale;
            position = ToImVec(origin + element.Point(local + offset));
        }
    }
    draw.PopClipRect();
}
