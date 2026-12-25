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
    const float3 luminanceWeights = float3(0.2126f, 0.7152f, 0.0722f);
    const float brightness = clamp(dot(BaseColorFactor.rgb, luminanceWeights) / 0.386f, 0.07f, 1.1f);
    return float4(EncodeSRGB(lerp(sky * brightness, BaseColorFactor.rgb, 0.28f + 0.32f * horizon)), 1.0f);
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
