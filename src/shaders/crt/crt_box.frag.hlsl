// CRT pass 0 (box): the shown part of the screen averaged down to PS1 pixels in linear light, then the brightness. At a
// scale above 1 the source is crt_box_rows's sums.
#include "crt.hlsli"

float4 main(float4 position : SV_Position) : SV_Target
{
    float3 color;
    if (boxScale == 1)
    {
        color = source.Load(int3(origin.zw + int2(position.xy), 0)).rgb;
    }
    else
    {
        int2 first = int2(int(position.x), int(position.y) * int(boxScale));
        float3 sum = 0.0;
        for (uint y = 0; y < boxScale; y++)
            sum += source.Load(int3(first + int2(0, y), 0)).rgb;
        color = sqrt(sum / float(boxScale * boxScale));
    }
    if (gamma != 1.0)
        color = pow(color, gamma);
    return float4(color, 1.0);
}
