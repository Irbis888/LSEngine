#define SURFACE_PARTICLE
#define SURFACE_CUSTOM_PIXEL
#include "Surface.hlsli"

float4 ShadePixel(SurfaceInterpolants input, bool frontFace)
{
    const float4 color = ReadBaseColor(input.uv) * input.particleColor;
    clip(color.a - 0.002f);
    return float4(EncodeSRGB(color.rgb), color.a);
}

#include "SurfaceOutput.hlsli"
