#pragma once

#if defined(DEBUG) || defined(_DEBUG)
#define _CRTDBG_MAP_ALLOC
#include <crtdbg.h>
#endif


#include <span>
#include <string>
#include <vector>
#include <memory>
#include <optional>
#include <unordered_map>
#include <cassert>
#include <iostream>
#include <GameTimer.h>
#include <windows.h>
#include <entt/entt.hpp>
#include <glm/glm.hpp>
#include <glm/gtc/matrix_transform.hpp>
#include <tracy/Tracy.hpp>

#include "PhysicsCommons.h"

struct SkinMatrix;
struct Vertex;

using MeshID = uint32_t;
using MaterialID = uint32_t;
using TextureID = uint32_t;


struct InputState
{
    // is_pressed 
    bool keys[256] = {};

	// is_just_pressed 
    bool keysPressed[256] = {};
    bool keysReleased[256] = {};

    // мышь
    bool mouseButtons[8] = {};
    bool mouseButtonsPressed[8] = {};
    bool mouseButtonsReleased[8] = {};

    float mouseWheelDelta = 0.0f;

    float mouseDeltaX = 0.0f;
    float mouseDeltaY = 0.0f;

    int mouseX = 0;
    int mouseY = 0;

    bool firstMouse = true;
};


struct ViewportClick
{
    glm::vec2 viewportUV;
    float aspectRatio;
};

using ViewportPointer = ViewportClick;

inline std::optional<ViewportPointer> MakeViewportPointer(glm::vec2 point, glm::vec2 size)
{
    if (!(std::isfinite(size.x) && std::isfinite(size.y) && size.x > 0.0f && size.y > 0.0f && point.x >= 0.0f && point.y >= 0.0f &&
        point.x < size.x && point.y < size.y))
    {
        return std::nullopt;
    }
    return ViewportPointer{point / size, size.x / size.y};
}

struct FrameContext
{
    GameTimer& timer;
    InputState input;

    float physDT;
    std::optional<ViewportClick> click;
    std::optional<ViewportPointer> pointer;
    std::optional<glm::vec2> edgeScrollPointer;
};



struct TransformComponent
{
	glm::vec3 position;
	glm::vec3 rotation;
	glm::vec3 scale;
};
inline glm::vec3 LightDirectionFromRotation(const glm::vec3& rotationAngles)
{
    glm::mat4 rotation(1.0f);
    rotation = glm::rotate(rotation, rotationAngles.z, glm::vec3(0, 0, 1));
    rotation = glm::rotate(rotation, rotationAngles.y, glm::vec3(0, 1, 0));
    rotation = glm::rotate(rotation, rotationAngles.x, glm::vec3(1, 0, 0));
    return glm::normalize(glm::vec3(rotation * glm::vec4(0, 0, 1, 0)));
}

struct TagComponent
{
	std::string tag;
};
struct MeshComponent
{
    MeshID meshID = 0;
    MaterialID inlineMaterial = 0;
    std::string error;
};
struct MaterialComponent
{
    std::string assetPath;
    MaterialID material = 0;
    std::string error;
};

// Within each opaque/blended queue: lower layers first, then camera distance and entity ID.
struct RenderOrderComponent
{
    int layer = 0;
};

struct CameraComponent
{
    float fov;           // Field of view in degrees
    float nearZ;         // Near plane distance
    float farZ;          // Far plane distance
    float aspectRatio;   // Width/Height ratio

    // Cached matrices (updated by CameraControlSystem)
    glm::mat4 viewMatrix;
    glm::mat4 projMatrix;
};

struct AmbientLightComponent
{
    glm::vec3 color{1.0f};
    float intensity = 0.25f;
    bool enabled = true;
};

struct DirectionalLightComponent
{
    glm::vec3 color = glm::vec3(1.0f);
    float intensity = 1.0f;
    bool enabled = true;
};

struct PointLightComponent
{
    glm::vec3 color = glm::vec3(1.0f);
    float intensity = 1.0f;
    float falloffStart = 1.0f;
    float falloffEnd = 25.0f;
    bool enabled = true;
};

struct SpotLightComponent
{
    glm::vec3 color = glm::vec3(1.0f);
    float intensity = 1.0f;
    float falloffStart = 1.0f;
    float falloffEnd = 35.0f;
    float spotPower = 32.0f;
    bool enabled = true;
};

struct DirectionalLightData
{
    glm::vec3 strength = glm::vec3(1.0f);
    glm::vec3 direction = glm::vec3(0.0f, -1.0f, 0.0f);
};

struct PointLightData
{
    glm::vec3 strength = glm::vec3(1.0f);
    glm::vec3 position = glm::vec3(0.0f);
    float falloffStart = 1.0f;
    float falloffEnd = 25.0f;
};

struct SpotLightData
{
    glm::vec3 strength = glm::vec3(1.0f);
    glm::vec3 position = glm::vec3(0.0f);
    glm::vec3 direction = glm::vec3(0.0f, -1.0f, 0.0f);
    float falloffStart = 1.0f;
    float falloffEnd = 35.0f;
    float spotPower = 32.0f;
};

constexpr int RenderDirectionalLightCount = 1;
constexpr int RenderPointLightCount = 2;
constexpr int RenderSpotLightCount = 3;
constexpr int RenderEmissiveLightOffset = RenderDirectionalLightCount + RenderPointLightCount + RenderSpotLightCount;
constexpr int RenderEmissiveLightCount = 4;

struct SceneLightData
{
    glm::vec4 ambient = glm::vec4(0.25f, 0.25f, 0.28f, 1.0f);
    std::vector<DirectionalLightData> directionalLights;
    std::vector<PointLightData> pointLights;
    std::vector<SpotLightData> spotLights;
    std::vector<PointLightData> emissiveLights;
};




struct DebugVertex
{
    glm::vec3 position = glm::vec3(0.0f);
    glm::vec4 color = glm::vec4(1.0f);
};

struct ViewportPickResult
{
    uint64_t request = 0;
    uint64_t sceneGeneration = 0;
    entt::entity entity = entt::null;
};

enum class MeshPreviewMode
{
    Lit,
    Unlit,
    Wireframe
};

struct MeshPreview
{
    MeshID mesh = 0;
    float yaw = 0;
    float pitch = 0.16f;
    float zoom = 1;
    MeshPreviewMode mode = MeshPreviewMode::Lit;
    std::vector<MaterialID> materials;
    int isolatedSubmesh = -1;
    std::span<const SkinMatrix> pose;
};

class IRenderAdapter
{
public:
    IRenderAdapter() = default;
    virtual ~IRenderAdapter() = default;

    virtual void Init(void* windowHandle, uint32_t width, uint32_t height) = 0;
    virtual void SetResourceManager(class ResourceManager* resourceManager) = 0;
    virtual void BeginFrame() = 0;
    virtual void EndFrame() = 0;
    virtual uint64_t ResizeEditorViewport(uint32_t width, uint32_t height)
    {
        return 0;
    }
    virtual glm::uvec2 GetEditorViewportSize() const
    {
        return glm::uvec2(0);
    }
    virtual void BeginScene(bool editor, bool visible) {}
    virtual void EndScene() {}
    virtual void SetRenderEntity(entt::entity entity) {}
    virtual void RequestViewportPick(uint32_t x, uint32_t y, uint64_t request, uint64_t sceneGeneration) {}
    virtual bool PollViewportPick(ViewportPickResult& result)
    {
        return false;
    }
    virtual bool ReloadShaders() = 0;
    virtual void SetTimeData(float TotalTime, float DeltaTime) = 0;

    virtual void SetTransform(const TransformComponent& world) = 0;
    virtual void SetCamera(const CameraComponent& camera, const TransformComponent& transform) = 0;
    virtual void SetLights(const SceneLightData& lights) = 0;
    virtual void UpdCB() = 0;

    virtual void SetMaterial(MaterialID material) = 0;

    virtual void DrawIndexed(
        uint32_t indexCount,
        uint32_t startIndex,
        int32_t baseVertex
    ) = 0;

    virtual void SetSkinPalette(std::span<const SkinMatrix>) {}
    virtual void DrawMesh(MeshID meshId) = 0;
    virtual void DrawParticleBatch(std::span<const Vertex> vertices, MaterialID material) {}
    virtual void DrawDebugLines(std::span<const DebugVertex> vertices) {}
    virtual void DrawDebugTriangles(std::span<const DebugVertex> vertices) {}
    virtual void DrawMeshWithMaterial(MeshID meshId, MaterialID material)
    {
        DrawMesh(meshId);
    }
    virtual uint64_t MaterialPreviewTexture()
    {
        return 0;
    }
    virtual uint64_t TexturePreview(TextureID texture)
    {
        return 0;
    }
    virtual std::optional<glm::vec2> ProjectScenePoint(glm::vec3 position) const
    {
        return std::nullopt;
    }
    virtual void DrawMaterialPreview(MeshID mesh, float rotation) {}
    virtual uint64_t MeshPreviewTexture()
    {
        return 0;
    }
    virtual void DrawMeshPreview(const MeshPreview& preview) {}
    virtual uint64_t CharacterPreviewTexture() { return 0; }
    virtual void DrawCharacterPreview(const MeshPreview& preview) {}
    virtual void QueueMeshUpload(MeshID mesh) {}
    virtual void DrawSubmesh(MeshID meshId, uint32_t submeshIndex) = 0;
    virtual void DrawSubmeshWithMaterial(MeshID meshId, uint32_t submeshIndex, MaterialID material)
    {
        DrawSubmesh(meshId, submeshIndex);
    }
    virtual bool PrepareTerrain(const std::shared_ptr<const struct TerrainResource>&) { return false; }
    virtual void DrawTerrain(const struct TerrainResource&, const TransformComponent&,
        const struct TerrainComponent&, const std::vector<struct TerrainDrawChunk>&) {}
    virtual bool TerrainVisible(const glm::vec3&, const glm::vec3&) const { return true; }
    virtual glm::vec3 TerrainCameraPosition() const { return {}; }
    virtual size_t TerrainGpuBytes() const { return 0; }
    virtual void OnResize(int width, int height) = 0;

    // Named GPU region around the commands recorded until the matching EndGpuRegion.
    // Visible as nested events in RenderDoc/PIX and as GPU zones in Tracy. Regions must nest.
    virtual void BeginGpuRegion(const char* name)
    {
    }
    virtual void EndGpuRegion()
    {
    }
};

// Scoped GPU region: closes on every exit path of the enclosing block.
class GpuRegion
{
public:
    GpuRegion(IRenderAdapter& adapter, const char* name)
        : mAdapter(adapter)
    {
        mAdapter.BeginGpuRegion(name);
    }

    ~GpuRegion()
    {
        mAdapter.EndGpuRegion();
    }

    GpuRegion(const GpuRegion&) = delete;
    GpuRegion& operator=(const GpuRegion&) = delete;

private:
    IRenderAdapter& mAdapter;
};

class ISystem
{
public:
	//ISystem();
	virtual ~ISystem() = default;

	virtual void Update(entt::registry& reg, const FrameContext& context) {}
};


class DxException
{
public:
    DxException() = default;
    DxException(HRESULT hr, const std::wstring& functionName, const std::wstring& filename, int lineNumber);

    std::wstring ToString()const;

    HRESULT ErrorCode = S_OK;
    std::wstring FunctionName;
    std::wstring Filename;
    int LineNumber = -1;
};
