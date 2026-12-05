#include "Surface.hlsli"

float4 ShadeSky(SurfaceInterpolants input)
{
    const float3 ray = normalize(input.worldPosition - EyePosition);
    const float elevation = asin(saturate(ray.y));
    const float azimuth = atan2(ray.x, ray.z);
    const float2 uv = float2(azimuth * 0.318309886f + 0.5f, 0.93f - saturate(elevation * 1.3f) * 0.9f);
    float3 sky = BaseColorMap.Sample(SurfaceSampler, uv).rgb;
    if ((TextureFlags & 1u) != 0)
    {
        sky = DecodeSRGB(sky);
    }
    const float horizon = 1.0f - smoothstep(0.0f, 0.5f, ray.y);
    return float4(EncodeSRGB(lerp(sky, BaseColorFactor.rgb, 0.18f * horizon)), 1.0f);
}

#ifdef EDITOR_VIEWPORT
struct SkyOutput
{
    float4 color : SV_Target0;
    uint identifier : SV_Target1;
};

SkyOutput PS(SurfaceInterpolants input)
{
    SkyOutput output;
    output.color = ShadeSky(input);
    output.identifier = 0;
    return output;
}
#else
float4 PS(SurfaceInterpolants input) : SV_Target0
{
    return ShadeSky(input);
}
#endif
