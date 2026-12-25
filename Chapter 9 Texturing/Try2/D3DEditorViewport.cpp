#include "D3DRenderAdapter.h"
#include <algorithm>
#include <cstring>
#include <cmath>

void D3DRenderAdapter::CollectEditorTargets()
{
    const UINT64 completedFence = mFence->GetCompletedValue();
    while (!mRetiredEditorTargets.empty() && mRetiredEditorTargets.front()->retireFence <= completedFence)
    {
        mFreeEditorDescriptors.push_back(mRetiredEditorTargets.front()->srvIndex);
        mRetiredEditorTargets.pop_front();
    }
}

glm::uvec2 D3DRenderAdapter::GetEditorViewportSize() const
{
    return mEditorTarget ? glm::uvec2(mEditorTarget->width, mEditorTarget->height) : glm::uvec2(0);
}

uint64_t D3DRenderAdapter::ResizeEditorViewport(uint32_t width, uint32_t height)
{
    if (!width || !height)
    {
        return 0;
    }
    width = std::min(width, 8192u);
    height = std::min(height, 8192u);
    CollectEditorTargets();
    if (mEditorTarget && mEditorTarget->width == width && mEditorTarget->height == height)
    {
        return GetGPUDescriptorHandle(mEditorTarget->srvIndex).ptr;
    }
    // Reserved range below the engine's allocator (1024), separate from ImGui (900..963).
    if (mFreeEditorDescriptors.empty())
    {
        for (UINT descriptor = 980; descriptor < 996; ++descriptor)
        {
            bool used = mEditorTarget && mEditorTarget->srvIndex == descriptor;
            for (const auto& retired : mRetiredEditorTargets)
            {
                used |= retired->srvIndex == descriptor;
            }
            if (!used)
            {
                mFreeEditorDescriptors.push_back(descriptor);
            }
        }
    }
    if (mFreeEditorDescriptors.empty())
    {
        // Keep the previous image until a fence releases a slot. Never wait for resize.
        return mEditorTarget ? GetGPUDescriptorHandle(mEditorTarget->srvIndex).ptr : 0;
    }
    auto target = CreateEditorTarget(width, height, mFreeEditorDescriptors.back(), true);
    mFreeEditorDescriptors.pop_back();
    if (mEditorTarget)
    {
        mEditorTarget->retireFence = mCurrentFence + 1;
        mRetiredEditorTargets.push_back(std::move(mEditorTarget));
    }
    mEditorTarget = std::move(target);
    return GetGPUDescriptorHandle(mEditorTarget->srvIndex).ptr;
}

std::unique_ptr<D3DRenderAdapter::EditorTarget> D3DRenderAdapter::CreateEditorTarget(
    uint32_t width, uint32_t height, UINT srvIndex, bool picking, bool preserveAlpha)
{
    auto target = std::make_unique<EditorTarget>();
    target->width = width;
    target->height = height;
    target->srvIndex = srvIndex;
    D3D12_DESCRIPTOR_HEAP_DESC heapDescription = {};
    heapDescription.Type = D3D12_DESCRIPTOR_HEAP_TYPE_RTV;
    heapDescription.NumDescriptors = picking ? 2 : 1;
    ThrowIfFailed(md3dDevice->CreateDescriptorHeap(&heapDescription, IID_PPV_ARGS(&target->rtvHeap)));
    heapDescription.Type = D3D12_DESCRIPTOR_HEAP_TYPE_DSV;
    heapDescription.NumDescriptors = 1;
    ThrowIfFailed(md3dDevice->CreateDescriptorHeap(&heapDescription, IID_PPV_ARGS(&target->dsvHeap)));
    const auto heapProperties = CD3DX12_HEAP_PROPERTIES(D3D12_HEAP_TYPE_DEFAULT);
    auto textureDescription = CD3DX12_RESOURCE_DESC::Tex2D(mBackBufferFormat, width, height, 1, 1);
    textureDescription.Flags = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
    D3D12_CLEAR_VALUE clearValue = {};
    clearValue.Format = mBackBufferFormat;
    ThrowIfFailed(md3dDevice->CreateCommittedResource(&heapProperties, D3D12_HEAP_FLAG_NONE,
        &textureDescription, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, &clearValue, IID_PPV_ARGS(&target->color)));
    if (picking)
    {
        textureDescription.Format = DXGI_FORMAT_R32_UINT;
        clearValue.Format = DXGI_FORMAT_R32_UINT;
        ThrowIfFailed(md3dDevice->CreateCommittedResource(&heapProperties, D3D12_HEAP_FLAG_NONE,
            &textureDescription, D3D12_RESOURCE_STATE_RENDER_TARGET, &clearValue, IID_PPV_ARGS(&target->identifiers)));
    }
    textureDescription.Format = mDepthStencilFormat;
    textureDescription.Flags = D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL;
    clearValue.Format = mDepthStencilFormat;
    clearValue.DepthStencil.Depth = 1.0f;
    ThrowIfFailed(md3dDevice->CreateCommittedResource(&heapProperties, D3D12_HEAP_FLAG_NONE,
        &textureDescription, D3D12_RESOURCE_STATE_DEPTH_WRITE, &clearValue, IID_PPV_ARGS(&target->depth)));
    auto colorView = target->rtvHeap->GetCPUDescriptorHandleForHeapStart();
    md3dDevice->CreateRenderTargetView(target->color.Get(), nullptr, colorView);
    if (picking)
    {
        const auto identifierView = CD3DX12_CPU_DESCRIPTOR_HANDLE(colorView, 1, mRtvDescriptorSize);
        md3dDevice->CreateRenderTargetView(target->identifiers.Get(), nullptr, identifierView);
    }
    md3dDevice->CreateDepthStencilView(target->depth.Get(), nullptr, target->dsvHeap->GetCPUDescriptorHandleForHeapStart());
    D3D12_SHADER_RESOURCE_VIEW_DESC shaderView = {};
    shaderView.Format = mBackBufferFormat;
    shaderView.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
    shaderView.Shader4ComponentMapping = picking || preserveAlpha ? D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING :
        D3D12_ENCODE_SHADER_4_COMPONENT_MAPPING(0, 1, 2, D3D12_SHADER_COMPONENT_MAPPING_FORCE_VALUE_1);
    shaderView.Texture2D.MipLevels = 1;
    auto descriptor = CD3DX12_CPU_DESCRIPTOR_HANDLE(mCbvSrvUavHeap->GetCPUDescriptorHandleForHeapStart(), target->srvIndex, mCbvSrvUavDescriptorSize);
    md3dDevice->CreateShaderResourceView(target->color.Get(), &shaderView, descriptor);
    return target;
}

void D3DRenderAdapter::BeginScene(bool editor, bool visible)
{
    mEditorScene = editor;
    mSceneVisible = visible && (!editor || mEditorTarget != nullptr);
    mFrameEntities.clear();
    mFrameEntities.push_back(entt::null);
    mRenderEntityID = 0;
    if (mSceneVisible)
    {
        // Closed in EndScene.
        BeginGpuRegion(editor ? "Scene (editor viewport: color + entity ID)" : "Scene");
    }
    if (!mSceneVisible || !editor)
    {
        return;
    }
    auto barrier = CD3DX12_RESOURCE_BARRIER::Transition(mEditorTarget->color.Get(),
        D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_RENDER_TARGET);
    mCommandList->ResourceBarrier(1, &barrier);
    auto renderView = mEditorTarget->rtvHeap->GetCPUDescriptorHandleForHeapStart();
    auto depthView = mEditorTarget->dsvHeap->GetCPUDescriptorHandleForHeapStart();
    mCommandList->OMSetRenderTargets(2, &renderView, TRUE, &depthView);
    const float background[] = {0.1f, 0.2f, 0.4f, 1.0f};
    const float emptyIdentifiers[] = {0, 0, 0, 0};
    mCommandList->ClearRenderTargetView(renderView, background, 0, nullptr);
    auto identifierView = CD3DX12_CPU_DESCRIPTOR_HANDLE(renderView, 1, mRtvDescriptorSize);
    mCommandList->ClearRenderTargetView(identifierView, emptyIdentifiers, 0, nullptr);
    mCommandList->ClearDepthStencilView(depthView, D3D12_CLEAR_FLAG_DEPTH | D3D12_CLEAR_FLAG_STENCIL, 1, 0, 0, nullptr);
    D3D12_VIEWPORT viewport = {0, 0, float(mEditorTarget->width), float(mEditorTarget->height), 0, 1};
    D3D12_RECT scissor = {0, 0, LONG(mEditorTarget->width), LONG(mEditorTarget->height)};
    mCommandList->RSSetViewports(1, &viewport);
    mCommandList->RSSetScissorRects(1, &scissor);
}

void D3DRenderAdapter::SetRenderEntity(entt::entity entity)
{
    if (mEditorScene)
    {
        mRenderEntityID = static_cast<uint32_t>(mFrameEntities.size());
        mFrameEntities.push_back(entity);
    }
}

void D3DRenderAdapter::RequestViewportPick(uint32_t x, uint32_t y, uint64_t request, uint64_t sceneGeneration)
{
    mPickX = x;
    mPickY = y;
    mPendingPick = {request, sceneGeneration, entt::null};
}

void D3DRenderAdapter::EndScene()
{
    if (mEditorScene && mSceneVisible)
    {
        auto colorBarrier = CD3DX12_RESOURCE_BARRIER::Transition(mEditorTarget->color.Get(),
            D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
        mCommandList->ResourceBarrier(1, &colorBarrier);
        if (mPendingPick.request && mPickReadbacks.size() < 4)
        {
            GpuRegion pickRegion(*this, "Picking readback (entity ID pixel)");
            PickReadback readback;
            readback.result = mPendingPick;
            readback.entities = mFrameEntities;
            readback.fence = mCurrentFence + 1;
            const auto heapProperties = CD3DX12_HEAP_PROPERTIES(D3D12_HEAP_TYPE_READBACK);
            const auto bufferDescription = CD3DX12_RESOURCE_DESC::Buffer(D3D12_TEXTURE_DATA_PLACEMENT_ALIGNMENT);
            ThrowIfFailed(md3dDevice->CreateCommittedResource(&heapProperties, D3D12_HEAP_FLAG_NONE,
                &bufferDescription, D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&readback.buffer)));
            auto identifierBarrier = CD3DX12_RESOURCE_BARRIER::Transition(mEditorTarget->identifiers.Get(),
                D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_COPY_SOURCE);
            mCommandList->ResourceBarrier(1, &identifierBarrier);
            D3D12_TEXTURE_COPY_LOCATION source = {};
            source.pResource = mEditorTarget->identifiers.Get();
            source.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
            D3D12_TEXTURE_COPY_LOCATION destination = {};
            destination.pResource = readback.buffer.Get();
            destination.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
            destination.PlacedFootprint.Footprint = {DXGI_FORMAT_R32_UINT, 1, 1, 1, D3D12_TEXTURE_DATA_PITCH_ALIGNMENT};
            const UINT pixelX = std::min(mPickX, mEditorTarget->width - 1);
            const UINT pixelY = std::min(mPickY, mEditorTarget->height - 1);
            D3D12_BOX pixelBox = {pixelX, pixelY, 0, pixelX + 1, pixelY + 1, 1};
            mCommandList->CopyTextureRegion(&destination, 0, 0, 0, &source, &pixelBox);
            identifierBarrier = CD3DX12_RESOURCE_BARRIER::Transition(mEditorTarget->identifiers.Get(),
                D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_RENDER_TARGET);
            mCommandList->ResourceBarrier(1, &identifierBarrier);
            mPickReadbacks.push_back(std::move(readback));
        }
    }
    if (mSceneVisible)
    {
        EndGpuRegion();
    }
    mPendingPick = {};
    auto renderView = CurrentBackBufferView();
    mCommandList->OMSetRenderTargets(1, &renderView, TRUE, nullptr);
    if (mEditorScene)
    {
        const float editorBackground[] = {0.06f, 0.065f, 0.075f, 1};
        mCommandList->ClearRenderTargetView(renderView, editorBackground, 0, nullptr);
    }
    mCommandList->RSSetViewports(1, &mScreenViewport);
    mCommandList->RSSetScissorRects(1, &mScissorRect);
}

bool D3DRenderAdapter::PollViewportPick(ViewportPickResult& result)
{
    if (mPickReadbacks.empty() || mPickReadbacks.front().fence > mFence->GetCompletedValue())
    {
        return false;
    }
    auto& readback = mPickReadbacks.front();
    D3D12_RANGE readRange = {0, sizeof(uint32_t)};
    void* pixels = nullptr;
    ThrowIfFailed(readback.buffer->Map(0, &readRange, &pixels));
    uint32_t identifier = 0;
    std::memcpy(&identifier, pixels, sizeof(identifier));
    const D3D12_RANGE writtenRange = {0, 0};
    readback.buffer->Unmap(0, &writtenRange);
    result = readback.result;
    if (identifier < readback.entities.size())
    {
        result.entity = readback.entities[identifier];
    }
    mPickReadbacks.pop_front();
    return true;
}

uint64_t D3DRenderAdapter::MaterialPreviewTexture()
{
    if (!mMaterialPreview)
    {
        // Slot 996 follows the resizable viewport pool (980..995).
        mMaterialPreview = CreateEditorTarget(512, 512, 996, false);
    }
    return GetGPUDescriptorHandle(mMaterialPreview->srvIndex).ptr;
}

void D3DRenderAdapter::DrawMaterialPreview(MeshID mesh, float rotation)
{
    if (!mesh || !mMaterialPreview)
    {
        return;
    }

    MeshPreview preview;
    preview.mesh = mesh;
    preview.yaw = rotation;
    RenderPreview(*mMaterialPreview, 1, preview, true);
}

uint64_t D3DRenderAdapter::MeshPreviewTexture()
{
    if (!mMeshPreview)
    {
        mMeshPreview = CreateEditorTarget(512, 512, 997, false);
    }
    return GetGPUDescriptorHandle(mMeshPreview->srvIndex).ptr;
}

void D3DRenderAdapter::DrawMeshPreview(const MeshPreview& preview)
{
    if (preview.mesh && mMeshPreview)
    {
        RenderPreview(*mMeshPreview, 2, preview, false);
    }
}

uint64_t D3DRenderAdapter::CharacterPreviewTexture()
{
    if (!mCharacterPreview)
    {
        mCharacterPreview = CreateEditorTarget(384, 384, 999, false, true);
    }
    return GetGPUDescriptorHandle(mCharacterPreview->srvIndex).ptr;
}

void D3DRenderAdapter::DrawCharacterPreview(const MeshPreview& preview)
{
    if (mCharacterPreview)
    {
        RenderPreview(*mCharacterPreview, 4, preview, false, true);
    }
}

void D3DRenderAdapter::RenderPreview(EditorTarget& target, UINT passIndex, const MeshPreview& preview, bool materialSphere,
    bool transparent)
{
    const auto* gpuMesh = GetMeshGPU(preview.mesh);
    if (!gpuMesh)
    {
        return;
    }
    GpuRegion previewRegion(*this, "Asset preview");
    const bool editorScene = mEditorScene;
    const PassConstants sceneConstants = mMainPassCB;
    mEditorScene = false;
    mPassConstantIndex = passIndex;
    mActivePreviewTarget = &target;
    mPreviewMode = preview.mode;
    auto barrier = CD3DX12_RESOURCE_BARRIER::Transition(target.color.Get(),
        D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_RENDER_TARGET);
    mCommandList->ResourceBarrier(1, &barrier);
    const auto renderView = target.rtvHeap->GetCPUDescriptorHandleForHeapStart();
    const auto depthView = target.dsvHeap->GetCPUDescriptorHandleForHeapStart();
    const float background[] = {0.14f, 0.16f, 0.19f, transparent ? 0.0f : 1.0f};
    mCommandList->OMSetRenderTargets(1, &renderView, TRUE, &depthView);
    mCommandList->ClearRenderTargetView(renderView, background, 0, nullptr);
    mCommandList->ClearDepthStencilView(depthView, D3D12_CLEAR_FLAG_DEPTH | D3D12_CLEAR_FLAG_STENCIL, 1, 0, 0, nullptr);

    const D3D12_VIEWPORT viewport{0, 0, float(target.width), float(target.height), 0, 1};
    const D3D12_RECT scissor{0, 0, LONG(target.width), LONG(target.height)};
    mCommandList->RSSetViewports(1, &viewport);
    mCommandList->RSSetScissorRects(1, &scissor);

    CameraComponent camera{};
    camera.fov = 0.65f;
    camera.nearZ = 0.1f;
    camera.farZ = 25;
    const auto& mesh = mResourceManager->GetMesh(preview.mesh);
    glm::vec3 center(0);
    float radius = 1;
    if (!materialSphere)
    {
        const auto& vertices = mesh.GetVertices();
        if (!vertices.empty())
        {
            glm::vec3 minimum = vertices.front().Position;
            glm::vec3 maximum = minimum;
            for (const auto& vertex : vertices)
            {
                minimum = glm::min(minimum, vertex.Position);
                maximum = glm::max(maximum, vertex.Position);
            }
            center = minimum + (maximum - minimum) * 0.5f;
            radius = std::max(glm::length(maximum - minimum) * 0.5f, 0.0001f);
        }
    }
    const float distance = materialSphere ? 4.0f : radius * 3.7f * preview.zoom;
    const glm::vec3 rotation = materialSphere ? glm::vec3(0) : glm::vec3(preview.pitch, preview.yaw, 0);
    const glm::vec3 direction(std::cos(rotation.x) * std::sin(rotation.y), -std::sin(rotation.x),
        std::cos(rotation.x) * std::cos(rotation.y));
    camera.nearZ = std::max(radius * 0.001f, distance - radius * 1.25f);
    camera.farZ = distance + radius * 3;
    SetCamera(camera, TransformComponent{center - direction * distance, rotation, {1, 1, 1}});

    SceneLightData lighting;
    lighting.ambient = {0.25f, 0.27f, 0.32f, 1.0f};
    lighting.directionalLights.push_back({{2.4f, 2.25f, 2.05f}, glm::normalize(glm::vec3(0.5f, -0.65f, 0.75f))});
    lighting.pointLights.push_back({{1.1f, 1.45f, 2.3f}, center + radius * glm::vec3(2, 1.4f, -2), radius, radius * 9});
    SetLights(lighting);
    UpdCB();
    const TransformComponent transform = materialSphere
        ? TransformComponent{{0, 0, 0}, {0.12f, preview.yaw, 0}, {2, 2, 2}}
        : TransformComponent{{0, 0, 0}, {0, 0, 0}, {1, 1, 1}};
    SetTransform(transform);
    auto palette = preview.pose;
    if (palette.empty() && mesh.animation)
    {
        palette = mesh.animation->bindPalette;
    }
    SetSkinPalette(palette);
    for (bool blended : {false, true})
    {
        for (uint32_t index = 0; index < mesh.submeshes.size(); ++index)
        {
            if (preview.isolatedSubmesh >= 0 && index != static_cast<uint32_t>(preview.isolatedSubmesh))
            {
                continue;
            }
            const MaterialID material = index < preview.materials.size() && preview.materials[index]
                ? preview.materials[index] : mesh.submeshes[index].material;
            const auto& surface = mResourceManager->GetMaterial(material);
            if (blended == (surface.base && surface.base->renderState.blendEnabled))
            {
                DrawGpuSubmesh(*gpuMesh, index, material);
            }
        }
    }

    barrier = CD3DX12_RESOURCE_BARRIER::Transition(target.color.Get(),
        D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
    mCommandList->ResourceBarrier(1, &barrier);
    const auto backBuffer = CurrentBackBufferView();
    mCommandList->OMSetRenderTargets(1, &backBuffer, TRUE, nullptr);
    mCommandList->RSSetViewports(1, &mScreenViewport);
    mCommandList->RSSetScissorRects(1, &mScissorRect);

    mEditorScene = editorScene;
    mPassConstantIndex = 0;
    SetSkinPalette({});
    mPreviewMode = MeshPreviewMode::Lit;
    mActivePreviewTarget = nullptr;
    mMainPassCB = sceneConstants;
}

namespace
{
    constexpr UINT ThumbnailSize = 128;
    constexpr UINT ThumbnailRowBytes = ThumbnailSize * 4;
    constexpr UINT ThumbnailBytes = ThumbnailRowBytes * ThumbnailSize;
    constexpr UINT ThumbnailFirstDescriptor = 832;
}

void D3DRenderAdapter::GenerateThumbnail(const MeshPreview& preview, bool sphere, const std::string& key)
{
    if (mThumbnailReadback.buffer || !preview.mesh || !GetMeshGPU(preview.mesh))
    {
        return;
    }
    if (!mThumbnailTarget)
    {
        mThumbnailTarget = CreateEditorTarget(ThumbnailSize, ThumbnailSize, 998, false);
    }
    RenderPreview(*mThumbnailTarget, 3, preview, sphere);
    const auto heap = CD3DX12_HEAP_PROPERTIES(D3D12_HEAP_TYPE_READBACK);
    const auto description = CD3DX12_RESOURCE_DESC::Buffer(ThumbnailBytes);
    ThrowIfFailed(md3dDevice->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &description,
        D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&mThumbnailReadback.buffer)));
    auto* color = mThumbnailTarget->color.Get();
    auto barrier = CD3DX12_RESOURCE_BARRIER::Transition(color,
        D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_COPY_SOURCE);
    mCommandList->ResourceBarrier(1, &barrier);
    const D3D12_PLACED_SUBRESOURCE_FOOTPRINT footprint{0,
        {mBackBufferFormat, ThumbnailSize, ThumbnailSize, 1, ThumbnailRowBytes}};
    const CD3DX12_TEXTURE_COPY_LOCATION source(color, 0);
    const CD3DX12_TEXTURE_COPY_LOCATION destination(mThumbnailReadback.buffer.Get(), footprint);
    mCommandList->CopyTextureRegion(&destination, 0, 0, 0, &source, nullptr);
    barrier = CD3DX12_RESOURCE_BARRIER::Transition(color,
        D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
    mCommandList->ResourceBarrier(1, &barrier);
    mThumbnailReadback.key = key;
    mThumbnailReadback.fence = mCurrentFence + 1;
}

bool D3DRenderAdapter::PollThumbnail(std::string& key, std::vector<uint8_t>& pixels)
{
    if (!mThumbnailReadback.buffer || mFence->GetCompletedValue() < mThumbnailReadback.fence)
    {
        return false;
    }
    void* mapped = nullptr;
    const D3D12_RANGE readRange{0, ThumbnailBytes};
    ThrowIfFailed(mThumbnailReadback.buffer->Map(0, &readRange, &mapped));
    const auto* bytes = static_cast<const uint8_t*>(mapped);
    pixels.assign(bytes, bytes + ThumbnailBytes);
    const D3D12_RANGE writtenRange{0, 0};
    mThumbnailReadback.buffer->Unmap(0, &writtenRange);
    key = std::move(mThumbnailReadback.key);
    mThumbnailReadback = {};
    return true;
}

void D3DRenderAdapter::QueueThumbnailPixels(const std::string& key, std::vector<uint8_t> pixels)
{
    if (pixels.size() == ThumbnailBytes && mThumbnailUploads.size() < 16)
    {
        mThumbnailUploads.emplace_back(key, std::move(pixels));
    }
}

uint64_t D3DRenderAdapter::FindThumbnail(const std::string& key)
{
    for (UINT index = 0; index < mThumbnailSlots.size(); ++index)
    {
        auto& slot = mThumbnailSlots[index];
        if (slot.key == key && slot.texture)
        {
            slot.lastUse = mCurrentFence + 1;
            return GetGPUDescriptorHandle(ThumbnailFirstDescriptor + index).ptr;
        }
    }
    return 0;
}

void D3DRenderAdapter::PumpThumbnailUploads()
{
    for (int uploaded = 0; uploaded < 2 && !mThumbnailUploads.empty(); ++uploaded)
    {
        auto& [key, pixels] = mThumbnailUploads.front();
        if (FindThumbnail(key))
        {
            mThumbnailUploads.pop_front();
            continue;
        }
        const auto iterator = std::min_element(mThumbnailSlots.begin(), mThumbnailSlots.end(),
            [](const ThumbnailSlot& first, const ThumbnailSlot& second)
            {
                return first.lastUse < second.lastUse;
            });
        auto& slot = *iterator;
        if (slot.lastUse > mFence->GetCompletedValue())
        {
            return;
        }
        const UINT index = ThumbnailFirstDescriptor + static_cast<UINT>(iterator - mThumbnailSlots.begin());
        auto texture = std::make_unique<TextureGPU>();
        const auto heap = CD3DX12_HEAP_PROPERTIES(D3D12_HEAP_TYPE_DEFAULT);
        const auto description = CD3DX12_RESOURCE_DESC::Tex2D(DXGI_FORMAT_R8G8B8A8_UNORM,
            ThumbnailSize, ThumbnailSize, 1, 1);
        ThrowIfFailed(md3dDevice->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &description,
            D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&texture->Resource)));
        const auto upload = CD3DX12_HEAP_PROPERTIES(D3D12_HEAP_TYPE_UPLOAD);
        const auto uploadDescription = CD3DX12_RESOURCE_DESC::Buffer(ThumbnailBytes);
        ThrowIfFailed(md3dDevice->CreateCommittedResource(&upload, D3D12_HEAP_FLAG_NONE, &uploadDescription,
            D3D12_RESOURCE_STATE_GENERIC_READ, nullptr, IID_PPV_ARGS(&texture->UploadHeap)));
        D3D12_SUBRESOURCE_DATA source{pixels.data(), ThumbnailRowBytes, ThumbnailBytes};
        UpdateSubresources(mCommandList.Get(), texture->Resource.Get(), texture->UploadHeap.Get(), 0, 0, 1, &source);
        const auto barrier = CD3DX12_RESOURCE_BARRIER::Transition(texture->Resource.Get(),
            D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
        mCommandList->ResourceBarrier(1, &barrier);
        const CD3DX12_CPU_DESCRIPTOR_HANDLE descriptor(mCbvSrvUavHeap->GetCPUDescriptorHandleForHeapStart(),
            index, mCbvSrvUavDescriptorSize);
        md3dDevice->CreateShaderResourceView(texture->Resource.Get(), nullptr, descriptor);
        slot = {key, std::move(texture), mCurrentFence + 1};
        mThumbnailUploads.pop_front();
    }
    for (auto& slot : mThumbnailSlots)
    {
        if (slot.texture && slot.lastUse <= mFence->GetCompletedValue())
        {
            slot.texture->UploadHeap.Reset();
        }
    }
}
