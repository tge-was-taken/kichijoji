// PS1 primitive pixels: 4, 8 and 15-bit texels read from the sample copy of VRAM, texture window, modulation, dither,
// and the source half of the semi transparency modes. At a scale above 1 the top left texture pixel of each VRAM pixel
// gets the PS1's value and the others continue the polygon's gradients and texture mapping between them.
#include "vram.hlsli"

// The optional parts, compiled out of the variants for batches that use none of their pixels' paths: the walk of a
// polygon at whole pixel positions, and bilinear filtering.
#ifndef WALK
#define WALK 1
#endif
#ifndef FILTER
#define FILTER 1
#endif

// The sample copy's top left texture pixel of each VRAM pixel, 1024x512 (the sample copy itself at 1x).
Texture2D<float4> texelVram : register(t1, space2);
SamplerState texelSampler : register(s1, space2);

cbuffer Batch : register(b0, space3)
{
    uint texels;     // 0: all, 1: only those without the STP bit, 2: only those with it, 3: all, only STP ones blend
    uint scale;      // texture pixels per VRAM pixel
    uint trueColor;  // 8-bit color without dither, else 5-bit color dithered where the draw asks
    uint scaledTexels;  // the texels are at `scale` in both textures (a wide copy), not 1x in texelVram
    int2 origin;     // the target's top left in VRAM pixels
};

static const uint flagTextured = 1, flagRaw = 2, flagDither = 4, flagPolygon = 8, flagGouraud = 16, flagSubpixel = 64,
    flagFiltered = 128;
static const uint texelsOpaque = 1, texelsBlended = 2, texelsMixed = 3;
static const uint blendAverage = 1, blendQuarter = 4;
// F's factor in (B + F) / 2, under a half so the blend rounds down as the PS1 does (render_gpu.cpp has B's).
static const float averageFactor = 0.5 - 1.0 / 128.0;
// B's factor in (B + F) / 2 (render_gpu.cpp averageFactor).
static const float averageTargetFactor = 0.5 - 1.0 / 64.0;
static const int dither[16] = {-4, 0, -3, 1, 2, -2, 3, -1, -3, 1, -4, 0, 3, -1, 2, -2};

// A texel's 15-bit word and its 8-bit color.
struct Texel
{
    uint word;
    int3 color;
};

// sub: the texture pixel inside a 15-bit texel; indexed texels and CLUT entries are read at their top left.
// The color of a VRAM pixel's top left texture pixel, from the 1x copy.
uint4 readTexelColor(int2 position)
{
    if (scaledTexels != 0)
        return readColor(position, int2(0, 0), scale);
    return getColor(texelVram.Load(int3(position & int2(1023, 511), 0)));
}

Texel readTexel(int2 uv, int2 sub, uint clut, uint page)
{
    int2 base = int2((page & 0xF) * 64, (page >> 4 & 1) * 256);
    uint depth = page >> 7 & 3;
    int2 position = base + uv;
    int2 at = sub;
    if (depth == 0)
    {
        uint index = getWord(readTexelColor(base + int2(uv.x >> 2, uv.y))) >> ((uv.x & 3) * 4) & 0xF;
        position = int2((clut & 0x3F) * 16 + index, clut >> 6 & 0x1FF);
        at = int2(0, 0);
    }
    else if (depth == 1)
    {
        uint index = getWord(readTexelColor(base + int2(uv.x >> 1, uv.y))) >> ((uv.x & 1) * 8) & 0xFF;
        position = int2((clut & 0x3F) * 16 + index, clut >> 6 & 0x1FF);
        at = int2(0, 0);
    }
    uint4 color = all(at == 0) ? readTexelColor(position) : readColor(position, at, scale);
    Texel texel;
    texel.word = getWord(color);
    texel.color = int3(color.rgb);
    return texel;
}

int2 applyWindow(int2 texel, uint window)
{
    int2 windowMask = int2(window & 0x1F, window >> 5 & 0x1F) * 8;
    int2 windowOffset = int2(window >> 10 & 0x1F, window >> 15 & 0x1F) * 8;
    return (texel & ~windowMask) | (windowOffset & windowMask);
}

// A texel's color in 8 bits: the true color value, or the 5-bit channels times 8.
float3 getTexelColor(Texel texel)
{
    if (trueColor != 0)
        return float3(texel.color);
    return float3(texel.word & 0x1F, texel.word >> 5 & 0x1F, texel.word >> 10 & 0x1F) * 8.0;
}

// Bilinear between the four texels around uv, whose centers are at whole UVs as the walk rounds. Each is clamped to
// the polygon's UV range, then wrapped by the texture window. Transparent texels (word 0) weigh nothing and the pixel
// is drawn where the others weigh at least half, so no black bleeds in; its STP bit is the heaviest texel's.
// @return false when the pixel is transparent
bool filterTexels(float2 uv, uint4 limits, uint window, uint clut, uint page, out uint stp, out float3 color)
{
    float2 start = floor(uv);
    float2 fraction = uv - start;
    float weights[4] = {(1.0 - fraction.x) * (1.0 - fraction.y), fraction.x * (1.0 - fraction.y),
        (1.0 - fraction.x) * fraction.y, fraction.x * fraction.y};
    float covered = 0.0, heaviest = -1.0;
    stp = 0;
    color = float3(0.0, 0.0, 0.0);
    [unroll] for (uint i = 0; i < 4; ++i)
    {
        int2 texel = clamp(int2(start) + int2(i & 1, i >> 1), int2(limits.xy), int2(limits.zw)) & 0xFF;
        Texel value = readTexel(applyWindow(texel, window), int2(0, 0), clut, page);
        if (value.word == 0)
            continue;
        covered += weights[i];
        color += weights[i] * getTexelColor(value);
        if (weights[i] > heaviest)
        {
            heaviest = weights[i];
            stp = value.word >> 15;
        }
    }
    if (covered < 0.5)
        return false;
    color /= covered;
    return true;
}
// (delta << 16) * row / height truncated toward zero, from (delta << 16) = step * height + rest (draw.vert.hlsl).
// rest * row / height is under 512 and, unless whole, at least 1 / 511 from the next whole number away from zero, so
// nudged that way by more than the float error (2^-14) it truncates exactly.
int scaleEdge(int step, int rest, int row, float inverseHeight)
{
    int product = rest * row;
    return step * row + int(float(product) * inverseHeight + (product < 0 ? -1.0 / 4096.0 : 1.0 / 4096.0));
}

// (offset * step) >> 16 for offset in 0..65535, without a 64-bit product.
int scaleStep(int offset, int step)
{
    return offset * (step >> 16) + int((uint(offset) * uint(step & 0xFFFF)) >> 16);
}

// A polygon's values at a pixel as the PS1 walks it: the left edge's x and values on the pixel's row (x and colors
// exact, UV by a truncated per-row step), then from the first pixel of the row by the row steps, rounded at half.
// `fraction` moves the point inside the pixel along the gradients; uvSub is the texture pixel inside the texel.
struct Walk
{
    int3 color;
    int2 uv;
    int2 uvSub;
};

// The per triangle values draw.vert.hlsl computes for each half of the left edge.
struct EdgeHalves
{
    float2 inverseHeight;
    float4 columnStep0;
    float4 columnStep1;
    float2 columnStepV;
    int4 uvStep;
    int4 edgeStep0;
    int4 edgeStep1;
    int4 edgeRest;
};

Walk walkPolygon(int2 pixel, float2 fraction, int4 edgeX, int4 edgeY, uint3 edgeColor, uint4 edgeV, int4 rowStep,
    int rowStepV, EdgeHalves halves, bool gouraud, bool textured)
{
    bool second = edgeX.w == 0 && pixel.y >= edgeY.y;
    uint a = second ? 1 : 0;
    float inverseHeight = second ? halves.inverseHeight.y : halves.inverseHeight.x;
    float4 columnStep = second ? halves.columnStep1 : halves.columnStep0;
    float2 uvColumnStep = float2(columnStep.w, second ? halves.columnStepV.y : halves.columnStepV.x);
    int2 uvStep = second ? halves.uvStep.zw : halves.uvStep.xy;
    int4 edgeStep = second ? halves.edgeStep1 : halves.edgeStep0;
    int2 packed = second ? halves.edgeRest.zw : halves.edgeRest.xy;
    int row = pixel.y - edgeY[a];
    int left = edgeX[a] * 65536 + scaleEdge(edgeStep.x, packed.x << 16 >> 16, row, inverseHeight);
    int first = (left + 0xFFFF) >> 16;
    int offset = first * 65536 - left, steps = pixel.x - first;
    int3 colorA = int3(edgeColor[a] & 0xFF, edgeColor[a] >> 8 & 0xFF, edgeColor[a] >> 16 & 0xFF);
    int2 uvA = int2(edgeColor[a] >> 24, edgeV[a]);
    Walk walk = (Walk)0;
    // Only the values the polygon uses: the color walk for gouraud shading, the UV walk for a texture.
    if (gouraud)
    {
        int3 edgeRest = int3(packed.x >> 16, packed.y << 16 >> 16, packed.y >> 16);
        [unroll] for (uint i = 0; i < 3; ++i)
        {
            int leftColor = colorA[i] * 65536 + scaleEdge(edgeStep[i + 1], edgeRest[i], row, inverseHeight);
            int inside = int(round(fraction.x * float(rowStep[i]) + fraction.y * columnStep[i]));
            walk.color[i] = (leftColor + scaleStep(offset, rowStep[i]) + 0x8000 + steps * rowStep[i] + inside) >> 16;
        }
    }
    if (!textured)
        return walk;
    int2 step = int2(rowStep.w, rowStepV);
    [unroll] for (uint j = 0; j < 2; ++j)
    {
        int leftUv = uvA[j] * 65536 + row * uvStep[j];
        int inside = int(round(fraction.x * float(step[j]) + fraction.y * uvColumnStep[j]));
        int topLeft = leftUv + scaleStep(offset, step[j]) + 0x8000 + steps * step[j], value = topLeft + inside;
        // Texture pixels count from the start of the texel at the pixel's top left, so that point reads it as at 1x.
        int at = (value & 0xFFFF) * int(scale) >> 16, start = (topLeft & 0xFFFF) * int(scale) >> 16;
        walk.uv[j] = (value >> 16) - (at < start ? 1 : 0);
        walk.uvSub[j] = at - start + (at < start ? int(scale) : 0);
    }
    return walk;
}

// The inputs match draw.vert's outputs for the same WALK.
float4 main(float4 position : SV_Position, noperspective float2 uv : TEXCOORD0, noperspective float3 color : TEXCOORD1,
    nointerpolation uint flags : TEXCOORD2, nointerpolation uint2 clutPage : TEXCOORD3,
    nointerpolation uint window : TEXCOORD4,
#if WALK
    nointerpolation int4 edgeX : TEXCOORD5, nointerpolation int4 edgeY : TEXCOORD6,
    nointerpolation uint3 edgeColor : TEXCOORD7, nointerpolation uint4 edgeV : TEXCOORD8,
    nointerpolation int4 rowStep : TEXCOORD9, nointerpolation int rowStepV : TEXCOORD10,
#endif
    nointerpolation uint4 uvLimits : TEXCOORD11,
#if WALK
    nointerpolation float2 inverseHeight : TEXCOORD12, nointerpolation float4 columnStep0 : TEXCOORD13,
    nointerpolation float4 columnStep1 : TEXCOORD14, nointerpolation float2 columnStepV : TEXCOORD15,
    nointerpolation int4 uvStep : TEXCOORD16, nointerpolation uint4 walkLimits : TEXCOORD17,
#endif
    nointerpolation int4 area : TEXCOORD18
#if WALK
    , nointerpolation int4 edgeStep0 : TEXCOORD19, nointerpolation int4 edgeStep1 : TEXCOORD20,
    nointerpolation int4 edgeRest : TEXCOORD21
#endif
    ) : SV_Target
{
    // The PS1 samples at the pixel's corner, the rasterizer interpolates at its center.
    float2 corner = uv - 0.5 * (ddx(uv) + ddy(uv)) + 1.0 / 1024.0;
    // Floored, since a target left of VRAM's origin has pixels at negative x. The texture pixel's center is half of
    // one from a multiple of the scale, far more than the float error.
    int2 target = int2(position.xy) + origin * int(scale);
    int2 pixel = int2(floor((float2(target) + 0.5) / float(scale)));
    int2 sub = target - pixel * int(scale);
    // The draw area: left, top, right, bottom exclusive.
    if (any(pixel < area.xy) || any(pixel >= area.zw))
        discard;
    // The primitive's blend (0: none, 1: (B + F) / 2, 2: B + F, 3: B - F, 4: B + F / 4) and mask bit, after its page.
    uint blend = texels == texelsOpaque ? 0 : clutPage.y >> 9 & 7;
    uint setMask = clutPage.y >> 12 & 1;
    int offset = (flags & flagDither) != 0 && trueColor == 0 ? dither[(pixel.y & 3) * 4 + (pixel.x & 3)] : 0;
    int3 shade = int3(floor(color));
    int2 texel = int2(floor(corner)) & 0xFF;
    int2 texelSub = int2(frac(corner) * float(scale));
    if ((flags & flagSubpixel) != 0)
    {
        // Shifted like a walked polygon, so the values interpolated at the center are those at the top left
        // corner; rounded at half as the walk rounds.
        shade = int3(floor(color + 0.5));
        float2 value = uv + 0.5;
        texel = int2(floor(value));
        texelSub = int2(frac(value) * float(scale));
        texel = clamp(texel, int2(uvLimits.xy), int2(uvLimits.zw)) & 0xFF;
    }
#if WALK
    // A flat untextured polygon takes nothing from the walk.
    else if ((flags & flagPolygon) != 0 && (flags & (flagGouraud | flagTextured)) != 0)
    {
        EdgeHalves halves = {inverseHeight, columnStep0, columnStep1, columnStepV, uvStep, edgeStep0, edgeStep1, edgeRest};
        Walk walk = walkPolygon(pixel, float2(sub) / float(scale), edgeX, edgeY, edgeColor, edgeV, rowStep, rowStepV,
            halves, (flags & flagGouraud) != 0, (flags & flagTextured) != 0);
        if ((flags & flagGouraud) != 0)
            shade = walk.color;
        texel = walk.uv;
        texelSub = walk.uvSub;
        // Points inside a pixel stay on the polygon's texels, where rounding could step past its UV range.
        if (any(sub != 0))
            texel = clamp(texel, int2(walkLimits.xy), int2(walkLimits.zw));
        texel &= 0xFF;
    }
#endif
    int3 result;
    uint mask = setMask;
    if ((flags & flagTextured) != 0)
    {
        uint stp;
        int3 value;  // 8 bits per channel; multiples of 8 unless true color or filtered
#if FILTER
        if ((flags & flagFiltered) != 0)
        {
            float3 filtered;
            if (!filterTexels(uv, uvLimits, window, clutPage.x, clutPage.y, stp, filtered))
                discard;
            value = int3(round(filtered));
        }
        else
#endif
        {
            Texel texelValue = readTexel(applyWindow(texel, window), texelSub, clutPage.x, clutPage.y);
            if (texelValue.word == 0)
                discard;
            stp = texelValue.word >> 15;
            value = int3(getTexelColor(texelValue));
        }
        if ((texels == texelsOpaque && stp != 0) || (texels == texelsBlended && stp == 0))
            discard;
        mask |= stp;
        if (texels == texelsMixed && stp == 0)
            blend = 0;
        if (trueColor != 0)
            result = (flags & flagRaw) != 0 ? value : clamp(value * shade / 128, 0, 255);
        else if ((flags & flagRaw) != 0)
            result = clamp((value + 4) >> 3, 0, 31);
        else
            result = clamp((value * shade / 128 + offset) >> 3, 0, 31);
    }
    // A fill: the 15-bit color in the top 5 bits of each channel, true color as the 5-bit value scaled to 8 bits.
    else if ((flags & flagRaw) != 0)
        result = trueColor != 0 ? ((shade >> 3) * 255 + 15) / 31 : shade >> 3;
    else
        result = trueColor != 0 ? clamp(shade, 0, 255) : clamp((shade + offset) >> 3, 0, 31);
    float3 output;
    if (trueColor != 0)
    {
        output = float3(result) / 255.0;
        if (blend == blendAverage)
            output *= 0.5;
        else if (blend == blendQuarter)
            output *= 0.25;
    }
    else
    {
        output = float3(result) / 31.0;
        if (blend == blendAverage)
            output *= averageFactor;
        else if (blend == blendQuarter)
            output = float3(result >> 2) / 31.0;
    }
    // The mask bit inverted. Texels mixed: 1 - B's factor, which the pipeline takes as B's factor and stores squared.
    // True color's constant 0.5 blends as 127/255 on dzn and matches it on Vulkan, so its alpha is 128/255.
    float alpha = 1.0 - float(mask);
    if (texels == texelsMixed && blend == 0)
        alpha = 1.0;
    else if (texels == texelsMixed)
        alpha = blend != blendAverage ? 0.0 : (trueColor != 0 ? 128.0 / 255.0 : 1.0 - averageTargetFactor);
    return float4(output.b, output.g, output.r, alpha);
}
