// CRT passes 12 and 13 (post_h, post_v) in one: the blur after the RGB split, the tube's edge, brightness with a soft
// highlight roll-off, and gamma.
// Draws the picture's rectangle of the window, mixed with the plain picture (other, the box pass) by the intensity.
// With KEPT it writes a second target too, the window's kept copy, which saves a copy pass.
#include "crt.hlsli"

Texture2D<float4> other : register(t1, space2);
SamplerState otherSampler : register(s1, space2);

float4 getColor(float4 position)
{
    float2 uv = getTexCoord(position);
    float2 tube = warpTube(uv, outputSize.xy);
    float frame = getTubeFrame(tube, outputSize.xy);
    float3 color = blurPost(uv);
    color *= frame;
    color *= bright;
    float start = clamp(knee, 0.5, 0.999);
    float3 over = max(color - start, 0.0);
    color = min(color, start) + (1.0 - start) * (1.0 - exp(-over / (1.0 - start)));
    float3 crt = pow(clamp(color, 0.0, 1.0), 1.0 / 2.2);
    float3 plain = other.SampleLevel(otherSampler, tube, 0.0).rgb * frame;
    return float4(lerp(plain, crt, intensity), 1.0);
}

#if KEPT
struct Output
{
    float4 color : SV_Target0;
    float4 kept : SV_Target1;
};

Output main(float4 position : SV_Position)
{
    Output output;
    output.color = getColor(position);
    output.kept = output.color;
    return output;
}
#else
float4 main(float4 position : SV_Position) : SV_Target
{
    return getColor(position);
}
#endif
