// PS1 primitives: VRAM pixel positions to clip space over the target (VRAM, or a screen sized target whose top left
// is VRAM pixel `origin`), drawn at `scale` texture pixels per VRAM pixel.
#ifndef WALK
#define WALK 1
#endif

cbuffer Target : register(b0, space1)
{
    uint scale;
    uint pad;
    int2 origin;
    uint2 size;  // in VRAM pixels
};

struct Input
{
    int2 position : TEXCOORD0;
    int2 uv : TEXCOORD1;
    uint4 color : TEXCOORD2;  // r, g, b, flags
    uint2 clutPage : TEXCOORD3;
    uint window : TEXCOORD4;
    int4 edgeX : TEXCOORD5;
    int4 edgeY : TEXCOORD6;
    uint3 edgeColor : TEXCOORD7;
    uint4 edgeV : TEXCOORD8;
    int4 rowStep : TEXCOORD9;
    int rowStepV : TEXCOORD10;
    int2 subpixel : TEXCOORD11;  // the position's fraction in 1/256 pixels
    uint4 uvLimits : TEXCOORD12;
    int2 subUv : TEXCOORD13;  // the UV's fraction in 1/256 texels
    int4 area : TEXCOORD14;   // the pixels it may draw: left, top, right, bottom exclusive
};

// The outputs only the walk reads are left out without it: D3D12 links a stage's outputs to the next stage's inputs
// by register, and the fragment shader's unused inputs are dropped, so both must declare the same list.
struct Output
{
    float4 position : SV_Position;
    noperspective float2 uv : TEXCOORD0;
    noperspective float3 color : TEXCOORD1;
    nointerpolation uint flags : TEXCOORD2;
    nointerpolation uint2 clutPage : TEXCOORD3;
    nointerpolation uint window : TEXCOORD4;
#if WALK
    nointerpolation int4 edgeX : TEXCOORD5;
    nointerpolation int4 edgeY : TEXCOORD6;
    nointerpolation uint3 edgeColor : TEXCOORD7;
    nointerpolation uint4 edgeV : TEXCOORD8;
    nointerpolation int4 rowStep : TEXCOORD9;
    nointerpolation int rowStepV : TEXCOORD10;
#endif
    nointerpolation uint4 uvLimits : TEXCOORD11;
#if WALK
    nointerpolation float2 inverseHeight : TEXCOORD12;  // 1 / height of the left edge's first and second half
    nointerpolation float4 columnStep0 : TEXCOORD13;    // r, g, b, u per row down a column, first half
    nointerpolation float4 columnStep1 : TEXCOORD14;    // the same, second half
    nointerpolation float2 columnStepV : TEXCOORD15;    // v per row down a column, both halves
    nointerpolation int4 uvStep : TEXCOORD16;           // u, v per row along the left edge in 16.16, both halves
    nointerpolation uint4 walkLimits : TEXCOORD17;      // lowest u and v of the polygon's corners, then the highest
#endif
    nointerpolation int4 area : TEXCOORD18;
#if WALK
    nointerpolation int4 edgeStep0 : TEXCOORD19;  // x, r, g, b per row in 16.16 truncated, first half
    nointerpolation int4 edgeStep1 : TEXCOORD20;  // the same, second half
    nointerpolation int4 edgeRest : TEXCOORD21;   // their remainders by the height, two per int, first half then second
#endif
};

// A walked polygon's values for the half of its left edge from corner a to b; the fragment shader uses them per pixel.
struct EdgeHalf
{
    float inverseHeight;
    float4 columnStep;
    float columnStepV;
    int2 uvStep;
    int4 edgeStep;
    int2 edgeRest;
};

EdgeHalf getEdgeHalf(Input input, uint a, uint b)
{
    EdgeHalf part = (EdgeHalf)0;
    int height = input.edgeY[b] - input.edgeY[a];
    if (height == 0)
        return part;
    int3 colorA = int3(input.edgeColor[a] & 0xFF, input.edgeColor[a] >> 8 & 0xFF, input.edgeColor[a] >> 16 & 0xFF);
    int3 colorB = int3(input.edgeColor[b] & 0xFF, input.edgeColor[b] >> 8 & 0xFF, input.edgeColor[b] >> 16 & 0xFF);
    int2 uvA = int2(input.edgeColor[a] >> 24, input.edgeV[a]), uvB = int2(input.edgeColor[b] >> 24, input.edgeV[b]);
    // The left edge's x per row, for the change of a value down a column.
    float edgeSlope = float(input.edgeX[b] - input.edgeX[a]) / float(height);
    [unroll] for (uint i = 0; i < 3; ++i)
        part.columnStep[i] = float(colorB[i] - colorA[i]) * 65536.0 / float(height) - edgeSlope * float(input.rowStep[i]);
    part.columnStep.w = float(uvB.x - uvA.x) * 65536.0 / float(height) - edgeSlope * float(input.rowStep.w);
    part.columnStepV = float(uvB.y - uvA.y) * 65536.0 / float(height) - edgeSlope * float(input.rowStepV);
    part.uvStep = (uvB - uvA) * 65536 / height;
    part.inverseHeight = 1.0 / float(height);
    // (delta << 16) = step * height + rest, so (delta << 16) * row / height = step * row + rest * row / height, both
    // truncated toward zero as they have the same sign.
    int4 delta = int4(input.edgeX[b] - input.edgeX[a], colorB - colorA) * 65536;
    part.edgeStep = delta / height;
    int4 rest = delta - part.edgeStep * height;
    part.edgeRest = int2((rest.x & 0xFFFF) | rest.y << 16, (rest.z & 0xFFFF) | rest.w << 16);
    return part;
}

static const uint flagPolygon = 8, flagLine = 32;

Output main(Input input)
{
    Output output;
    // A polygon covers the pixels whose top left corner is inside it: shifted by half a texture pixel, the
    // rasterizer's center samples land on the texture pixels' corners, so the top left texture pixel of each VRAM
    // pixel is covered as the PS1 covers it, with the same rule for samples on an edge. A line covers the pixels whose
    // center is inside its quad: shifted so the top left texture pixel's center is the VRAM pixel's.
    float shift = (input.color.a & flagPolygon) != 0 ? 0.5 / float(scale) : 0.0;
    if ((input.color.a & flagLine) != 0)
        shift = 0.5 / float(scale) - 0.5;
    float2 position = float2(input.position - origin) + float2(input.subpixel) / 256.0 + shift;
    output.position = float4(position.x * 2.0 / float(size.x) - 1.0, 1.0 - position.y * 2.0 / float(size.y), 0.0, 1.0);
    output.uv = float2(input.uv) + float2(input.subUv) / 256.0;
    output.color = float3(input.color.rgb);
    output.flags = input.color.a;
    output.clutPage = input.clutPage;
    output.window = input.window;
    output.uvLimits = input.uvLimits;
    output.area = input.area;
#if WALK
    output.edgeX = input.edgeX;
    output.edgeY = input.edgeY;
    output.edgeColor = input.edgeColor;
    output.edgeV = input.edgeV;
    output.rowStep = input.rowStep;
    output.rowStepV = input.rowStepV;
    // The long edge on the right splits the left edge at the middle corner.
    bool split = input.edgeX.w == 0;
    EdgeHalf first = getEdgeHalf(input, 0, split ? 1 : 2), second = getEdgeHalf(input, 1, 2);
    output.inverseHeight = float2(first.inverseHeight, second.inverseHeight);
    output.columnStep0 = first.columnStep;
    output.columnStep1 = second.columnStep;
    output.columnStepV = float2(first.columnStepV, second.columnStepV);
    output.uvStep = int4(first.uvStep, second.uvStep);
    output.edgeStep0 = first.edgeStep;
    output.edgeStep1 = second.edgeStep;
    output.edgeRest = int4(first.edgeRest, second.edgeRest);
    int3 us = int3(input.edgeColor >> 24), vs = int3(input.edgeV.xyz);
    output.walkLimits = uint4(min(us.x, min(us.y, us.z)), min(vs.x, min(vs.y, vs.z)), max(us.x, max(us.y, us.z)),
        max(vs.x, max(vs.y, vs.z)));
#endif
    return output;
}
