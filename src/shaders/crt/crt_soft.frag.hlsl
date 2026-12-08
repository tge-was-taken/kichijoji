// CRT pass 2 (soft): a small blur in every direction, in linear light, on the PS1's grid.
#include "crt.hlsli"

float4 main(float4 position : SV_Position) : SV_Target
{
    float2 uv = getTexCoord(position);
    float3 sum = 0.0;
    float weights = 0.0;
    for (int y = -2; y <= 2; y++)
    {
        for (int x = -2; x <= 2; x++)
        {
            float w = exp(-0.5 * float(x * x + y * y) / (softAll * softAll));
            float3 c = readSource(uv + float2(x, y) * sourceSize.zw);
            sum += w * c * c;
            weights += w;
        }
    }
    return float4(sqrt(sum / weights), 1.0);
}
