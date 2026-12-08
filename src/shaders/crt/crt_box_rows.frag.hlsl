// CRT pass 0 (box) at a scale above 1, first half: each screen row's squared pixels summed over a PS1 pixel's width.
#include "crt.hlsli"

float4 main(float4 position : SV_Position) : SV_Target
{
    int2 first = origin.zw + int2(int(position.x) * int(boxScale), int(position.y));
    float3 sum = 0.0;
    for (uint x = 0; x < boxScale; x++)
    {
        float3 c = source.Load(int3(first + int2(x, 0), 0)).rgb;
        sum += c * c;
    }
    return float4(sum, 1.0);
}
