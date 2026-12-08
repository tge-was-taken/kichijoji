// The window's picture: the shown part of the screen texture in its rectangle of the target, black around it, with
// the screen filter and brightness.
Texture2D<float4> screen : register(t0, space2);
SamplerState screenSampler : register(s0, space2);

cbuffer Present : register(b0, space3)
{
    int4 area;     // the picture in the target's pixels: x, y, w, h
    int4 crop;     // the part of the screen texture shown, in its pixels
    int2 size;     // of the screen texture
    uint filter;   // 0: nearest, 1: sharp bilinear
    float gamma;   // exponent of each channel, 1 for the screen as drawn
};

static const uint filterSharpBilinear = 1;

// Bilinear between the four screen pixels around `at`, where whole values are pixel centers; clamped at the edges.
// Loads only: the DXIL path refuses sampling this texture.
float3 readBilinear(float2 at)
{
    float2 start = floor(at);
    float2 fraction = at - start;
    int2 low = clamp(int2(start), int2(0, 0), size - 1), high = clamp(int2(start) + 1, int2(0, 0), size - 1);
    float3 top = lerp(screen.Load(int3(low.x, low.y, 0)).rgb, screen.Load(int3(high.x, low.y, 0)).rgb, fraction.x);
    float3 bottom = lerp(screen.Load(int3(low.x, high.y, 0)).rgb, screen.Load(int3(high.x, high.y, 0)).rgb, fraction.x);
    return lerp(top, bottom, fraction.y);
}

float4 main(float4 position : SV_Position) : SV_Target
{
    int2 pixel = int2(position.xy) - area.xy;
    if (any(pixel < 0) || any(pixel >= area.zw))
        return float4(0.0, 0.0, 0.0, 1.0);
    float3 color;
    if (filter == filterSharpBilinear)
    {
        // Each screen pixel fills the whole multiple of target pixels it covers; only the band between two is
        // interpolated.
        float2 texel = (float2(pixel) + 0.5) * float2(crop.zw) / float2(area.zw);
        float2 factor = max(floor(float2(area.zw) / float2(crop.zw)), 1.0);
        float2 start = floor(texel);
        float2 range = 0.5 - 0.5 / factor;
        float2 centered = texel - start - 0.5;
        float2 inside = (centered - clamp(centered, -range, range)) * factor + 0.5;
        color = readBilinear(float2(crop.xy) + start + inside - 0.5);
    }
    else
    {
        // The screen pixel under the target pixel's center, exact in integers; a center on the edge between two
        // pixels takes the right or lower one.
        int2 at = crop.xy + (pixel * 2 + 1) * crop.zw / (area.zw * 2);
        color = screen.Load(int3(at, 0)).rgb;
    }
    if (gamma != 1.0)
        color = pow(color, gamma);
    return float4(color, 1.0);
}
