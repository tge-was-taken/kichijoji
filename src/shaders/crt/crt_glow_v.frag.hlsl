// CRT pass 9 (glow_v): the vertical half of the glow.
#include "crt.hlsli"

static const int maxRadius = 16;

float4 main(float4 position : SV_Position) : SV_Target
{
    float2 uv = getTexCoord(position);
    float2 pixelStep = float2(0.0, sourceSize.w);
    float s = max(glowRadius * 0.6, 0.1);
    int radius = min(int(ceil(3.0 * s)), maxRadius);
    float3 sum = 0.0;
    float weights = 0.0;
    for (int j = -radius; j <= radius; j++)
    {
        float t = float(j);
        float w = exp(-0.5 * t * t / (s * s));
        sum += w * readSource(uv + t * pixelStep);
        weights += w;
    }
    return float4(sum / weights, 1.0);
}
