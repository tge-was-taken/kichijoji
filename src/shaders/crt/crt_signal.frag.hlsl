// CRT pass 4 (signal): luma and chroma low-pass with the rightward smear, TV peaking, hue and saturation, levels and
// S-curve. Alpha keeps the brightness before grading, which sets the beam width.
#include "crt.hlsli"

// The second input.
Texture2D<float4> other : register(t1, space2);
SamplerState otherSampler : register(s1, space2);

static const int firstTap = -32, lastTap = 64;

float4 main(float4 position : SV_Position) : SV_Target
{
    float2 uv = getTexCoord(position);
    float k = getWidthFactor(nativeSize.x);
    float2 pixelStep = float2(sourceSize.z, 0.0);
    float sY = lumaBlur * k;
    float tY = lumaTail * k;
    float sY2 = sqrt(sY * sY + 1.44 * k * k);
    float sC = chromaBlur * k;
    float tC = chromaTail * k;
    float sMax = max(max(sY2, sC), 0.5);
    int low = max(-int(ceil(4.0 * sMax)), firstTap);
    int high = min(int(ceil(4.0 * sMax + 6.0 * max(tY, tC))), lastTap);

    float y1 = 0.0, w1 = 0.0, y2 = 0.0, w2 = 0.0, w3 = 0.0;
    float2 chroma = 0.0;
    for (int j = low; j <= high; j++)
    {
        float t = float(j);
        float3 yiq = convertToYiq(readSource(uv - t * pixelStep));
        float3 weight = other.SampleLevel(otherSampler, float2((t + 32.5) * otherSize.z, 0.5 * otherSize.w), 0.0).rgb;
        y1 += weight.r * yiq.x;
        w1 += weight.r;
        y2 += weight.g * yiq.x;
        w2 += weight.g;
        chroma += weight.b * yiq.yz;
        w3 += weight.b;
    }
    float lumaLow = y1 / max(w1, 1e-6);
    float luma = lumaLow + peaking * (lumaLow - y2 / max(w2, 1e-6));
    float2 c = chroma / max(w3, 1e-6);
    float h = radians(hue);
    c = float2(c.x * cos(h) - c.y * sin(h), c.x * sin(h) + c.y * cos(h)) * saturation;

    float3 rgb = clamp(convertFromYiq(float3(luma, c)), 0.0, 1.0);
    float ungraded = max(rgb.r, max(rgb.g, rgb.b));

    rgb = clamp((rgb - levelBlack) / max(levelWhite - levelBlack, 0.01), 0.0, 1.0);
    float3 smooth = rgb * rgb * (3.0 - 2.0 * rgb);
    float3 amount = lerp(float3(curveHigh, curveHigh, curveHigh), float3(curveLow, curveLow, curveLow),
        step(rgb, float3(0.5, 0.5, 0.5)));
    rgb = rgb + amount * (smooth - rgb);
    return float4(rgb, ungraded);
}
