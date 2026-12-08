// CRT pass 5 (vblur): neighbouring scanlines blended in linear light; the output stays linear with the white point
// applied, alpha the linear brightness.
#include "crt.hlsli"

static const int maxRadius = 6;

float4 main(float4 position : SV_Position) : SV_Target
{
    float2 uv = getTexCoord(position);
    float exponent = 2.2 * gammaIn;
    float3 white = float3(whiteRed, whiteGreen, whiteBlue);
    float4 color;
    if (verticalBlur < 0.01)
    {
        color = pow(clamp(source.SampleLevel(sourceSampler, uv, 0.0), 0.0, 1.0), exponent);
    }
    else
    {
        float2 pixelStep = float2(0.0, sourceSize.w);
        int radius = min(int(ceil(3.0 * verticalBlur)), maxRadius);
        float4 sum = 0.0;
        float weights = 0.0;
        for (int j = -radius; j <= radius; j++)
        {
            float t = float(j);
            float w = exp(-0.5 * t * t / (verticalBlur * verticalBlur));
            sum += w * pow(clamp(source.SampleLevel(sourceSampler, uv + t * pixelStep, 0.0), 0.0, 1.0), exponent);
            weights += w;
        }
        color = sum / weights;
    }
    return float4(color.rgb * white, color.a);
}
