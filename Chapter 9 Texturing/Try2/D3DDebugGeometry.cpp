#include "D3DRenderAdapter.h"

#include <algorithm>
#include <array>
#include <stdexcept>

namespace
{
    constexpr UINT DebugVertexCapacity = 262144;
}

void D3DRenderAdapter::EnsureDebugPipelines()
{
    if (mDebugLinePipeline && mDebugTrianglePipeline && mDebugEditorLinePipeline && mDebugEditorTrianglePipeline)
    {
        return;
    }
    CD3DX12_ROOT_PARAMETER rootParameter;
    rootParameter.InitAsConstants(16, 0, 0, D3D12_SHADER_VISIBILITY_VERTEX);
    CD3DX12_ROOT_SIGNATURE_DESC rootDescription(1, &rootParameter, 0, nullptr,
        D3D12_ROOT_SIGNATURE_FLAG_ALLOW_INPUT_ASSEMBLER_INPUT_LAYOUT);
    ComPtr<ID3DBlob> serializedRoot;
    ComPtr<ID3DBlob> rootErrors;
    const HRESULT serializeResult = D3D12SerializeRootSignature(&rootDescription, D3D_ROOT_SIGNATURE_VERSION_1,
        &serializedRoot, &rootErrors);
    if (rootErrors)
    {
        OutputDebugStringA(static_cast<const char*>(rootErrors->GetBufferPointer()));
    }
    ThrowIfFailed(serializeResult);
    ThrowIfFailed(md3dDevice->CreateRootSignature(0, serializedRoot->GetBufferPointer(),
        serializedRoot->GetBufferSize(), IID_PPV_ARGS(&mDebugRootSignature)));

    auto vertexShader = d3dUtils::CompileShader(L"Shaders/NavigationDebug.hlsl", nullptr, "VSMain", "vs_5_1");
    auto pixelShader = d3dUtils::CompileShader(L"Shaders/NavigationDebug.hlsl", nullptr, "PSMain", "ps_5_1");
    auto editorPixelShader = d3dUtils::CompileShader(L"Shaders/NavigationDebug.hlsl", nullptr, "PSEditor", "ps_5_1");
    if (!vertexShader || !pixelShader || !editorPixelShader)
    {
        throw std::runtime_error("Navigation debug shader compilation failed");
    }
    const std::array<D3D12_INPUT_ELEMENT_DESC, 2> inputLayout = {
        D3D12_INPUT_ELEMENT_DESC{ "POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 0,
            D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0 },
        D3D12_INPUT_ELEMENT_DESC{ "COLOR", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, 12,
            D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0 }
    };
    D3D12_GRAPHICS_PIPELINE_STATE_DESC description{};
    description.pRootSignature = mDebugRootSignature.Get();
    description.InputLayout = { inputLayout.data(), static_cast<UINT>(inputLayout.size()) };
    description.VS = { vertexShader->GetBufferPointer(), vertexShader->GetBufferSize() };
    description.PS = { pixelShader->GetBufferPointer(), pixelShader->GetBufferSize() };
    description.RasterizerState = CD3DX12_RASTERIZER_DESC(D3D12_DEFAULT);
    description.RasterizerState.CullMode = D3D12_CULL_MODE_NONE;
    description.BlendState = CD3DX12_BLEND_DESC(D3D12_DEFAULT);
    auto& blend = description.BlendState.RenderTarget[0];
    blend.BlendEnable = true;
    blend.SrcBlend = D3D12_BLEND_SRC_ALPHA;
    blend.DestBlend = D3D12_BLEND_INV_SRC_ALPHA;
    blend.BlendOp = D3D12_BLEND_OP_ADD;
    blend.SrcBlendAlpha = D3D12_BLEND_ONE;
    blend.DestBlendAlpha = D3D12_BLEND_INV_SRC_ALPHA;
    blend.BlendOpAlpha = D3D12_BLEND_OP_ADD;
    description.DepthStencilState = CD3DX12_DEPTH_STENCIL_DESC(D3D12_DEFAULT);
    description.DepthStencilState.DepthWriteMask = D3D12_DEPTH_WRITE_MASK_ZERO;
    description.DepthStencilState.DepthFunc = D3D12_COMPARISON_FUNC_LESS_EQUAL;
    description.SampleMask = UINT_MAX;
    description.NumRenderTargets = 1;
    description.RTVFormats[0] = mBackBufferFormat;
    description.DSVFormat = mDepthStencilFormat;
    description.SampleDesc.Count = 1;

    description.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_LINE;
    ThrowIfFailed(md3dDevice->CreateGraphicsPipelineState(&description, IID_PPV_ARGS(&mDebugLinePipeline)));
    description.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
    ThrowIfFailed(md3dDevice->CreateGraphicsPipelineState(&description, IID_PPV_ARGS(&mDebugTrianglePipeline)));

    description.PS = { editorPixelShader->GetBufferPointer(), editorPixelShader->GetBufferSize() };
    description.BlendState.IndependentBlendEnable = true;
    description.NumRenderTargets = 2;
    description.RTVFormats[1] = DXGI_FORMAT_R32_UINT;
    description.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_LINE;
    ThrowIfFailed(md3dDevice->CreateGraphicsPipelineState(&description, IID_PPV_ARGS(&mDebugEditorLinePipeline)));
    description.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
    ThrowIfFailed(md3dDevice->CreateGraphicsPipelineState(&description, IID_PPV_ARGS(&mDebugEditorTrianglePipeline)));
}

void D3DRenderAdapter::DrawDebugLines(std::span<const DebugVertex> vertices)
{
    DrawDebugGeometry(vertices, true);
}

void D3DRenderAdapter::DrawDebugTriangles(std::span<const DebugVertex> vertices)
{
    DrawDebugGeometry(vertices, false);
}

void D3DRenderAdapter::DrawDebugGeometry(std::span<const DebugVertex> vertices, bool lines)
{
    if (!mCurrFrameResource || !mCommandList || !mSceneVisible || vertices.empty())
    {
        return;
    }
    EnsureDebugPipelines();
    auto& buffer = mCurrFrameResource->DebugVertices;
    if (!buffer)
    {
        buffer = std::make_unique<UploadBuffer<DebugVertex>>(md3dDevice.Get(), DebugVertexCapacity, false);
    }
    ID3D12PipelineState* pipeline = lines
        ? (mEditorScene ? mDebugEditorLinePipeline.Get() : mDebugLinePipeline.Get())
        : (mEditorScene ? mDebugEditorTrianglePipeline.Get() : mDebugTrianglePipeline.Get());
    mCommandList->SetPipelineState(pipeline);
    mCommandList->SetGraphicsRootSignature(mDebugRootSignature.Get());
    mCommandList->SetGraphicsRoot32BitConstants(0, 16, &mMainPassCB.ViewProj, 0);
    mCommandList->IASetPrimitiveTopology(lines
        ? D3D_PRIMITIVE_TOPOLOGY_LINELIST : D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    const UINT verticesPerPrimitive = lines ? 2u : 3u;
    size_t offset = 0;
    while (offset + verticesPerPrimitive <= vertices.size() && mNextDebugVertex < DebugVertexCapacity)
    {
        const UINT available = DebugVertexCapacity - mNextDebugVertex;
        const size_t remaining = vertices.size() - offset;
        UINT count = static_cast<UINT>(std::min<size_t>(available, remaining));
        count -= count % verticesPerPrimitive;
        if (count == 0)
        {
            break;
        }
        for (UINT index = 0; index < count; ++index)
        {
            buffer->CopyData(mNextDebugVertex + index, vertices[offset + index]);
        }
        const D3D12_VERTEX_BUFFER_VIEW view{
            buffer->Resource()->GetGPUVirtualAddress() + static_cast<UINT64>(mNextDebugVertex) * sizeof(DebugVertex),
            count * static_cast<UINT>(sizeof(DebugVertex)), static_cast<UINT>(sizeof(DebugVertex))
        };
        mCommandList->IASetVertexBuffers(0, 1, &view);
        mCommandList->DrawInstanced(count, 1, 0, 0);
        mNextDebugVertex += count;
        offset += count;
    }
}
