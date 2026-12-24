#define SURFACE_VERTEX_LIGHT
#define SURFACE_CUSTOM_PIXEL
#include "Surface.hlsli"

float4 ShadePixel(SurfaceInterpolants input, bool frontFace)
{
    const uint columns = 32;
    const uint rows = 16;
    const float2 atlasGrid = float2(columns, rows);
    // The mesh stores the stable tile phase in the integer part of U.
    const float phase = floor(input.uv.x) / 64.0f;
    const float2 atlasPosition = float2(frac(input.uv.x), input.uv.y) * atlasGrid;
    const uint2 firstCell = uint2(floor(atlasPosition));
    const uint baseTile = firstCell.y * columns + firstCell.x;
    const uint frameCount = max(1u, uint(ShaderParameters.x));
    const float framesPerSecond = abs(ShaderParameters.y);
    const float cycleDuration = frameCount / max(framesPerSecond, 1.0f);
    uint frame = 0;
    if (ShaderParameters.y > 0.0f)
    {
        frame = uint(fmod(TotalTime * framesPerSecond + floor(phase * frameCount), frameCount));
    }
    else if (ShaderParameters.y < 0.0f)
    {
        const float repeatTime = cycleDuration + 8.0f;
        const float elapsed = fmod(TotalTime + phase * repeatTime, repeatTime);
        if (elapsed < cycleDuration)
        {
            frame = min(uint(elapsed * framesPerSecond), frameCount - 1);
        }
    }

    const uint tile = baseTile + frame;
    const uint2 cell = uint2(tile % columns, tile / columns);
    // The source UVs already account for tile rotation and atlas gutters.
    const float2 uv = (float2(cell) + frac(atlasPosition)) / atlasGrid;
    float3 textureColor = BaseColorMap.SampleLevel(SurfaceSampler, uv, 0).rgb;
    if ((TextureFlags & 1u) != 0)
    {
        textureColor = DecodeSRGB(textureColor);
    }
    const float3 tint = lerp(float3(1, 1, 1), BaseColorFactor.rgb, 0.45f);
    return float4(EncodeSRGB(textureColor * tint * input.vertexLight), BaseColorFactor.a);
}

#include "SurfaceOutput.hlsli"
