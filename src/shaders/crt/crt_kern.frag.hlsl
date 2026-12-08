// CRT pass 3 (kern): the horizontal signal filter's weights for tap offsets -32 to 95, one texel each: luma, the wider
// luma copy for peaking, chroma.
#include "crt.hlsli"

float4 main(float4 position : SV_Position) : SV_Target
{
    float t = floor(position.x) - 32.0;
    float k = getWidthFactor(nativeSize.x);
    float sY = lumaBlur * k;
    float tY = lumaTail * k;
    float sY2 = sqrt(sY * sY + 1.44 * k * k);
    float sC = chromaBlur * k;
    float tC = chromaTail * k;
    return float4(computeExGauss(t, sY, tY), computeExGauss(t, sY2, tY), computeExGauss(t, sC, tC), 1.0);
}
