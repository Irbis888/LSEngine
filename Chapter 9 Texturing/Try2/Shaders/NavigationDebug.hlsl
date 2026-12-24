cbuffer DebugFrame : register(b0)
{
    float4x4 ViewProjection;
};

struct DebugVertex
{
    float3 position : POSITION;
    float4 color : COLOR0;
};

struct DebugInterpolants
{
    float4 clipPosition : SV_POSITION;
    float4 color : COLOR0;
};

DebugInterpolants VSMain(DebugVertex vertex)
{
    DebugInterpolants result;
    result.clipPosition = mul(float4(vertex.position, 1.0f), ViewProjection);
    result.color = vertex.color;
    return result;
}

float4 PSMain(DebugInterpolants input) : SV_Target0
{
    return input.color;
}

struct DebugEditorOutput
{
    float4 color : SV_Target0;
    uint identifier : SV_Target1;
};

DebugEditorOutput PSEditor(DebugInterpolants input)
{
    DebugEditorOutput result;
    result.color = input.color;
    result.identifier = 0;
    return result;
}
