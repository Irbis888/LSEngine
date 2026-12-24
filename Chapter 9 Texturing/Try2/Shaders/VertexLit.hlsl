#define SURFACE_VERTEX_LIGHT
#include "Surface.hlsli"

float3 ShadeSurface(SurfaceInterpolants input, bool frontFace, float3 baseColor)
{
    float lightingScale = 1.0f;
#ifdef SURFACE_TERRAIN_DEPTH
    uint width;
    uint height;
    ORMMap.GetDimensions(width, height);
    // The terrain bake starts one metre before the map origin at four texels per metre.
    const float2 depthUV = (input.worldPosition.xz + 1.0f) * 4.0f / float2(width, height);
    const float depth = ORMMap.SampleLevel(SurfaceSampler, depthUV, 0).r * ShaderParameters.y;
    lightingScale = rcp(1.0f + ShaderParameters.x * depth * depth);
#endif
    return baseColor * input.vertexLight * lightingScale + ReadEmissive(input.uv);
}

#include "SurfaceOutput.hlsli"
