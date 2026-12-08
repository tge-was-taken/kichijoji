// The display area of VRAM scaled to the screen texture: 15-bit or true color pixels, or 24-bit ones packed 3 bytes
// each (read at 1x).
#include "vram.hlsli"

cbuffer Display : register(b0, space3)
{
    int4 area;  // x, y, w, h in VRAM pixels (w in 24-bit pixels when rgb24)
    uint rgb24;
    uint scale;      // texture pixels per VRAM pixel
    uint trueColor;  // VRAM holds 8-bit channels
};

float4 main(float4 position : SV_Position, float2 screen : TEXCOORD0) : SV_Target
{
    if (rgb24 != 0)
    {
        int2 pixel = int2(floor(screen * float2(area.zw)));
        int byte = pixel.x * 3;
        int2 first = int2(area.x + byte / 2, area.y + pixel.y);
        uint low = readVram(first, scale), high = readVram(first + int2(1, 0), scale);
        uint bytes = (byte & 1) != 0 ? (low >> 8) | (high << 8) : low | (high << 16);
        return float4(float3(bytes & 0xFF, bytes >> 8 & 0xFF, bytes >> 16 & 0xFF) / 255.0, 1.0);
    }
    int2 target = int2(floor(screen * float2(area.zw) * float(scale)));
    int2 pixel = target / int(scale);
    uint4 color = readColor(area.xy + pixel, target - pixel * int(scale), scale);
    if (trueColor != 0)
        return float4(float3(color.rgb) / 255.0, 1.0);
    uint3 channels = color.rgb >> 3;
    return float4(float3(channels << 3 | channels >> 2) / 255.0, 1.0);
}
