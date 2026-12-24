#pragma once

#include <string>
#include <optional>

#include "ResourceManager.h"
#include "World.h"
#include "ScriptComponent.h"
#include "ParticleSystem.h"
#include "Terrain.h"
#include "SceneUI.h"
#if defined(LSENGINE_WITH_NAVIGATION)
#include "Navigation/NavigationTypes.h"
#endif
#include <filesystem>

class SceneSerializer
{
public:
    struct MeshDescription
    {
        std::optional<MeshID> existing;
        std::string source;
        std::string primitive;
        std::string path;
        uint32_t slices = 32;
        uint32_t stacks = 16;
        std::optional<MaterialDesc> material;
    };
    struct EntityDescription
    {
        std::string tag;
        TransformComponent transform;
        std::optional<MeshDescription> mesh;
        std::string materialAsset;
        bool hasMaterialComponent = false;
        std::optional<RenderOrderComponent> renderOrder;
        std::optional<CameraComponent> camera;
        std::optional<AmbientLightComponent> ambientLight;
        std::optional<DirectionalLightComponent> directionalLight;
        std::optional<PointLightComponent> pointLight;
        std::optional<SpotLightComponent> spotLight;
        std::optional<RigidbodyComponent> rigidbody;
        std::optional<ColliderComponent> collider;
        std::optional<ScriptComponent> script;
        std::optional<ParticleEmitterComponent> particleEmitter;
        std::optional<AnimationSettings> animation;
        std::optional<TerrainComponent> terrain;
        std::optional<CanvasComponent> canvas;
        std::optional<RectTransformComponent> rectTransform;
        std::optional<UIImageComponent> uiImage;
        std::optional<UITextComponent> uiText;
        std::optional<UIButtonComponent> uiButton;
#if defined(LSENGINE_WITH_NAVIGATION)
        std::optional<Navigation::NavMeshRegionComponent> navigationRegion;
        std::optional<Navigation::NavMeshSourceComponent> navigationSource;
        std::optional<Navigation::NavAgentComponent> navigationAgent;
        std::optional<Navigation::NavMeshFollowerComponent> navigationFollower;
#endif
        std::string runtimeResourceKey;
    };
    struct SceneData { std::vector<EntityDescription> entities; };

    // CPU-only file reading, JSON parsing and validation, safe inside a job.
    static MeshID RequestMesh(ResourceManager& resources, const MeshDescription& mesh);
    static MaterialDesc ReadMaterialAsset(const std::filesystem::path& file);
    static SceneData Read(const std::string& path, bool cacheRuntimeResources = false);
    // One entity object in the scene-entity format (tag defaults to defaultTag). CPU-only.
    static void SavePrefab(const entt::registry& registry, entt::entity entity,
        const std::filesystem::path& file, const std::filesystem::path& assetRoot);
    static EntityDescription ReadPrefab(const std::filesystem::path& file, const std::string& defaultTag);
    // Only the main thread may publish entities and request resources.
    static void CreateEntity(World& world, ResourceManager& resources, const EntityDescription& entity);
    // Adds the described components to an existing, still empty entity.
    static void Instantiate(entt::registry& registry, entt::entity entity, ResourceManager& resources,
        const EntityDescription& description);
    // Meshes are written as their source description (portable between runs). keepRuntimeMeshIds
    // also writes the session mesh id, which Play snapshots use to avoid re-creating resources.
    // Returns how many meshes had no source and could only be written as a session id.
    // portableOnly omits such meshes instead (scene files read by another process).
    // Paths of files inside assetRoot (the project folder) are written relative to it.
    static size_t Save(const World& world, const std::string& path, const std::filesystem::path& assetRoot = {},
        bool keepRuntimeMeshIds = false, bool portableOnly = false);
    static void Load(World& world, const std::string& path);
    static void Load(World& world, ResourceManager& resources, const std::string& path);
};

// How an entity's mesh was described (primitive/model + material), kept next to the runtime
// MeshComponent so the editor can save scenes that load again after a restart.
struct MeshSourceComponent
{
    SceneSerializer::MeshDescription mesh;
};
