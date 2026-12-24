#include "SceneSerializer.h"
#include "SceneUI.h"
#include "ImageIO.h"
#include "AssetPaths.h"
#include "ScriptRuntime.h"
#include <algorithm>
#include <filesystem>
#include <fstream>
#include <iostream>

namespace
{
    void Require(bool condition, const char* message)
    {
        if (!condition)
        {
            throw std::runtime_error(message);
        }
    }

    entt::entity Find(const entt::registry& registry, std::string_view id)
    {
        for (const auto entity : registry.view<const RectTransformComponent>())
        {
            if (registry.get<RectTransformComponent>(entity).id == id)
            {
                return entity;
            }
        }
        throw std::runtime_error("Missing UI entity");
    }

    glm::vec2 Center(const std::vector<SceneUI::Element>& layout, entt::entity entity)
    {
        const auto found = std::find_if(layout.begin(), layout.end(), [&](const SceneUI::Element& element)
        {
            return element.entity == entity;
        });
        Require(found != layout.end(), "Missing layout element");
        return found->Point(found->size * 0.5f);
    }
}

int main(int argc, char** argv)
{
    try
    {
        Require(argc == 3, "Expected engine and test output paths");
        const auto root = AssetPaths::FromUtf8(argv[1]);
        const auto output = AssetPaths::FromUtf8(argv[2]);
        const auto scene = root / "Games/BallField/Scenes/BallField.json";
        ResourceManager resources;
        World world;
        const auto parsed = SceneSerializer::Read(AssetPaths::ToUtf8(scene));
        for (auto description : parsed.entities)
        {
            if (description.rectTransform)
            {
                if (description.uiButton)
                {
                    Require(description.script.has_value(), "Ballfield button script missing");
                }
                // This CPU test isolates the UI fields; the full game test also saves the script.
                description.script.reset();
                SceneSerializer::CreateEntity(world, resources, description);
            }
        }
        auto& registry = world.registry;
        const auto button = Find(registry, "ballfield-ui-button");
        const auto image = Find(registry, "ballfield-ui-image");
        const auto label = Find(registry, "ballfield-ui-label");
        const auto showcase = Find(registry, "ballfield-showcase-button");
        Require(registry.get<UITextComponent>(showcase).text == "Character Showcase", "Showcase button label is missing");
        Require(registry.get<UITextComponent>(label).text == "Проверка UI", "UTF-8 text was corrupted");
        const auto& styles = registry.get<UIButtonComponent>(button).states;
        Require(styles[0].texture != styles[2].texture && styles[0].color != styles[1].color,
            "Independent button state visuals are missing");
        const auto png = ImageIO::Load(root / "Assets/Textures/UI/BallFieldProbe.png");
        Require(png.pixels[3] == 0 && png.pixels[(png.width * 20 + 20) * 4 + 3] > 0, "Texture alpha was lost");
        for (const glm::vec2 viewport : {glm::vec2(800, 600), glm::vec2(1920, 1080), glm::vec2(2560, 1080)})
        {
            const auto layout = SceneUI::Layout(registry, viewport);
            Require(layout.size() == 5, "Missing UI hierarchy");
            const auto center = Center(layout, button);
            Require(center.x > viewport.x / 2 && center.x < viewport.x && center.y > viewport.y / 2 && center.y < viewport.y,
                "Canvas scaling or anchors failed");
            Require(SceneUI::HitTest(registry, layout, center) == button, "Button hit test failed");
            Require(SceneUI::HitTest(registry, layout, Center(layout, showcase)) == showcase,
                "Showcase button is not independently clickable");
        }
        const glm::vec2 viewport(1280, 720);
        const auto originalCenter = Center(SceneUI::Layout(registry, viewport), button);
        auto& rect = registry.get<RectTransformComponent>(image);
        rect.rotation = 20;
        rect.scale = {0.8f, 0.9f};
        const auto transformed = SceneUI::Layout(registry, viewport);
        Require(Center(transformed, button) != originalCenter && SceneUI::HitTest(registry, transformed, Center(transformed, button)) == button,
            "Inherited rotation and scaling failed");
        rect.rotation = 0;
        rect.scale = {1, 1};
        rect.visible = false;
        Require(SceneUI::HitTest(registry, SceneUI::Layout(registry, viewport), originalCenter) == entt::null, "Hidden child received input");
        rect.visible = true;
        const auto overlay = registry.create();
        auto& overlayRect = registry.emplace<RectTransformComponent>(overlay, registry.get<RectTransformComponent>(button));
        overlayRect.id = "test-transparent-overlay";
        overlayRect.order = 2;
        auto& overlayButton = registry.emplace<UIButtonComponent>(overlay);
        overlayButton.states[0].color.a = 0;
        overlayButton.interactable = false;
        Require(SceneUI::HitTest(registry, SceneUI::Layout(registry, viewport), originalCenter) == overlay,
            "Transparent topmost button did not block underlying input");
        registry.destroy(overlay);

        const auto saved = output / "BallFieldUIRoundTrip.json";
        const auto prefab = output / "BallFieldUIButton.json";
        SceneSerializer::Save(world, AssetPaths::ToUtf8(saved), root);
        SceneSerializer::SavePrefab(registry, button, prefab, root);
        const auto restoredButton = SceneSerializer::ReadPrefab(prefab, "Button");
        Require(restoredButton.uiButton && restoredButton.rectTransform && restoredButton.uiText &&
            restoredButton.uiButton->states[2].texture == styles[2].texture && restoredButton.rectTransform->parent == "ballfield-ui-image",
            "Prefab lost UI data");
        World restored;
        SceneSerializer::Load(restored, resources, AssetPaths::ToUtf8(saved));
        const auto restoredImage = Find(restored.registry, "ballfield-ui-image");
        Require(restored.registry.get<UIImageComponent>(restoredImage).visual.texture == registry.get<UIImageComponent>(image).visual.texture &&
            restored.registry.get<UIImageComponent>(restoredImage).visual.color == registry.get<UIImageComponent>(image).visual.color &&
            SceneUI::Layout(restored.registry, viewport).size() == 5, "Scene lost UI data");
        std::ifstream script(root / "Games/BallField/Scripts/UIProbe.lua", std::ios::binary);
        const std::string source((std::istreambuf_iterator<char>(script)), std::istreambuf_iterator<char>());
        Require(!source.empty() && ScriptRuntime::CheckSyntax(source, "UIProbe.lua").empty(), "UI Lua syntax failed");
        std::ifstream showcaseScript(root / "Games/BallField/Scripts/OpenCharacterShowcase.lua", std::ios::binary);
        const std::string showcaseSource((std::istreambuf_iterator<char>(showcaseScript)), std::istreambuf_iterator<char>());
        Require(!showcaseSource.empty() && ScriptRuntime::CheckSyntax(showcaseSource, "OpenCharacterShowcase.lua").empty(),
            "Showcase button Lua syntax failed");
        std::filesystem::remove(saved);
        std::filesystem::remove(prefab);
        std::cout << "SCENE_UI_COMPONENTS_PASS: Ballfield alpha, UTF-8, anchors, hierarchy, rotation, overlap, UID scene/prefab round trip, Lua syntax\n";
        return 0;
    }
    catch (const std::exception& error)
    {
        std::cerr << "SCENE_UI_COMPONENTS_FAIL: " << error.what() << '\n';
        return 1;
    }
}
