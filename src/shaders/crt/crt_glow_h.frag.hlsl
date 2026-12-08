// CRT pass 8 (glow_h): the horizontal half of the glow, light spreading in the glass and phosphor.
#include "crt.hlsli"

static const int maxRadius = 24;

float4 main(float4 position : SV_Position) : SV_Target
{
    float2 uv = getTexCoord(position);
    float2 pixelStep = float2(sourceSize.z, 0.0);
    float s = max(glowRadius * 0.875 * getWidthFactor(nativeSize.x), 0.1);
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
