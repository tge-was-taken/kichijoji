// VRAM as the shaders read it, `scale` texture pixels per VRAM pixel: B5G5R5A1 holding raw PS1 words (PS1 red in the
// texture's blue channel), or R8G8B8A8 in the same channel order for true color.
Texture2D<float4> vram : register(t0, space2);
SamplerState vramSampler : register(s0, space2);

// The 8-bit red, green and blue and the mask bit of a VRAM texture pixel. Alpha holds the mask bit inverted (under a
// half: set), so the pipeline that blends only STP texels can write it (render_gpu.cpp getMixedBlendState).
uint4 getColor(float4 value)
{
    uint3 channels = uint3(round(value.rgb * 255.0));
    return uint4(channels.b, channels.g, channels.r, value.a < 0.5 ? 1 : 0);
}

// The color of texture pixel `sub` of a VRAM pixel, wrapped at 1024x512.
uint4 readColor(int2 position, int2 sub, uint scale)
{
    return getColor(vram.Load(int3((position & int2(1023, 511)) * int(scale) + sub, 0)));
}

// The 15-bit word of a color: the top 5 bits of each channel.
uint getWord(uint4 color)
{
    return color.r >> 3 | (color.g >> 3) << 5 | (color.b >> 3) << 10 | color.a << 15;
}

// The word of a VRAM pixel, from its top left texture pixel.
uint readVram(int2 position, uint scale)
{
    return getWord(readColor(position, int2(0, 0), scale));
}
