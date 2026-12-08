// CRT pass 10 (beam), at the picture's size: each scanline drawn as a gaussian beam whose width follows its
// brightness, plus the glow. Source is the glow, other the linear signal (alpha: brightness before grading).
#include "crt.hlsli"

// The second input.
Texture2D<float4> other : register(t1, space2);
SamplerState otherSampler : register(s1, space2);

float4 main(float4 position : SV_Position) : SV_Target
{
    float2 uv = warpTube(getTexCoord(position), outputSize.xy);
    if (uv.x < 0.0 || uv.x > 1.0 || uv.y < 0.0 || uv.y > 1.0)
        return float4(0.0, 0.0, 0.0, 1.0);
    float lines = otherSize.y;
    float ny = uv.y * lines;
    float3 sum = 0.0;
    float base = floor(ny - 0.5);
    for (int k = -1; k <= 2; k++)
    {
        float row = clamp(base + float(k), 0.0, lines - 1.0);
        float d = abs(ny - (base + float(k) + 0.5));
        float y = (row + 0.5) * otherSize.w;
        // Linear filtering mixes the two columns around uv.x, colour and brightness alike.
        float4 signal = other.SampleLevel(otherSampler, float2(uv.x, y), 0.0);
        float w = beamDark + (beamBright - beamDark) * sqrt(clamp(signal.a, 0.0, 1.0));
        sum += signal.rgb * exp(-0.5 * (d / w) * (d / w)) / (w * 2.5066);
    }
    sum += glow * readSource(uv);
    return float4(sum, 1.0);
}
