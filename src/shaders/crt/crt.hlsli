// Real CRT Phosphor v1.4.3 by gunkun, ported from its slang passes (real-crt-phosphor/LICENSE.txt). Shared by the
// crt_* passes. The box pass averages the internal scale down to PS1 pixels, as the shader's upscale presets do, so
// every later pass works on the PS1's grid: one content pixel per texel, one row per scanline.

// The shader's parameters (params.inc), set by CrtParameters in src/crt.cpp.
cbuffer Crt : register(b0, space3)
{
    float softAll;
    float lumaBlur, lumaTail, peaking, chromaBlur, chromaTail, saturation, hue;
    float levelBlack, levelWhite, curveLow, curveHigh, gammaIn, whiteRed, whiteGreen, whiteBlue;
    float verticalBlur, beamDark, beamBright;
    float glow, glowRadius;
    float maskPitch, maskSize, stripeDark, stripeBright, stripeEdge;
    float meltStart, meltEnd, meltDark, meltBright, meltBlob, converge;
    float rgbBlurX, rgbBlurY, knee, finalBlur, bright;
    float maskType, slotHeight, slotGap, slotEdge, slotMelt, slotLock, slotLines, slotShape, slotAdjust, slotDepth;
    float curvature, corner, vignette;
    float intensity;
};

// Sizes and per pass values, set by CrtPass in src/crt.cpp. A size is (w, h, 1 / w, 1 / h).
cbuffer CrtPass : register(b1, space3)
{
    float4 sourceSize;   // the first input
    float4 outputSize;   // the pass's output rectangle
    float4 otherSize;    // the second input: the kern weights (signal) or the signal (beam)
    float4 nativeSize;   // the picture in PS1 pixels
    int4 origin;         // xy: the output rectangle's top left in the target; zw: the crop's top left in the screen
    float4 blurTaps[13];  // post blur taps, horizontal: (weight, offset) twice each
    float4 blurTapsY[13]; // vertical
    float blurNorm, blurNormY;
    uint blurCount, blurCountY;
    uint boxScale;       // screen pixels per PS1 pixel
    float gamma;         // brightness: each channel to this power
};

Texture2D<float4> source : register(t0, space2);
SamplerState sourceSampler : register(s0, space2);

// The pass's texture coordinate: 0 to 1 over its output rectangle, at pixel centers.
float2 getTexCoord(float4 position)
{
    return (position.xy - float2(origin.xy)) * outputSize.zw;
}

float3 readSource(float2 uv) { return source.SampleLevel(sourceSampler, uv, 0.0).rgb; }

// GLSL's mod: the result has the sign of y.
float wrap(float x, float y) { return x - y * floor(x / y); }

// Filter reach in content pixels, scaled a little for wider screens (320 = 1.25).
float getWidthFactor(float width) { return clamp(width / 256.0, 0.5, 1.25); }

float3 convertToYiq(float3 c)
{
    return float3(dot(c, float3(0.299, 0.587, 0.114)), dot(c, float3(0.596, -0.274, -0.322)),
        dot(c, float3(0.211, -0.523, 0.312)));
}

float3 convertFromYiq(float3 c)
{
    return float3(c.x + 0.956 * c.y + 0.621 * c.z, c.x - 0.272 * c.y - 0.647 * c.z, c.x - 1.106 * c.y + 1.703 * c.z);
}

float computeErfc(float x)
{
    float z = abs(x);
    float t = 1.0 / (1.0 + 0.3275911 * z);
    float y = t * (0.254829592 + t * (-0.284496736 + t * (1.421413741 + t * (-1.453152027 + t * 1.061405429))))
        * exp(-z * z);
    return x >= 0.0 ? y : 2.0 - y;
}

// A gaussian followed by an RC low-pass: the smear trails to the right.
float computeExGauss(float t, float s, float tau)
{
    s = max(s, 0.05);
    if (tau < 0.05)
        return exp(-0.5 * t * t / (s * s));
    float l = 1.0 / tau;
    float e = clamp(l * (0.5 * l * s * s - t), -80.0, 80.0);
    return exp(e) * computeErfc((l * s * s - t) / (1.41421356 * s));
}

// RGB triad pitch in screen pixels (4K: 6 px, 2 per stripe).
float getTriadPitch(float outputHeight)
{
    float pitch = maskPitch;
    if (pitch < 0.5)
        pitch = max(3.0, floor(outputHeight / 2160.0 * 6.0 * maskSize + 0.5));
    return pitch;
}

// Integral of a normalised gaussian over [a, b], both already divided by sigma * sqrt(2).
float integrateNormal(float a, float b)
{
    if (a >= 0.0)
        return 0.5 * (computeErfc(a) - computeErfc(b));
    if (b <= 0.0)
        return 0.5 * (computeErfc(-b) - computeErfc(-a));
    return 1.0 - 0.5 * (computeErfc(-a) + computeErfc(b));
}

// Signed area of a smoothstep-edged stripe (full width w, edge fraction e) from its centre to x, in screen pixels.
float integrateStripe(float x, float w, float e)
{
    float h = 0.5 * w;
    float inner = h * (1.0 - e);
    float r = min(abs(x), h);
    float t = clamp((h - r) / max(h * e, 1e-8), 0.0, 1.0);
    float area = r <= inner ? r : inner + h * e * (0.5 - t * t * t + 0.5 * t * t * t * t);
    return sign(x) * area;
}

// Maps a point on the flat monitor to the curved tube's picture; the middle of each edge stays at the edge.
float2 warpTube(float2 uv, float2 size)
{
    float k = curvature;
    if (k < 0.0005)
        return uv;
    float a = size.x / max(size.y, 1.0);
    float2 c = uv * 2.0 - 1.0;
    float n = a * a + 1.0;
    float f = 1.0 + k * ((c.x * a) * (c.x * a) + c.y * c.y) / n;
    float2 e = float2(1.0 + k * a * a / n, 1.0 + k / n);
    return (c * f / e) * 0.5 + 0.5;
}

// Rounded picture corners (1 inside) and edge darkening, only with curvature.
float getTubeFrame(float2 w, float2 size)
{
    if (curvature < 0.0005)
        return 1.0;
    float radius = corner * min(size.x, size.y);
    float2 q = abs((w - 0.5) * size) - (0.5 * size - radius);
    float d = length(max(q, 0.0)) + min(max(q.x, q.y), 0.0) - radius;
    float inside = clamp(0.5 - d, 0.0, 1.0);
    float2 v = clamp(w, 0.0, 1.0);
    float darken = pow(clamp(16.0 * v.x * v.y * (1.0 - v.x) * (1.0 - v.y), 0.0, 1.0), 0.35 * vignette);
    return inside * darken;
}

// The post blur: horizontal taps times vertical taps. Linear filtering makes each 2D tap the product of the two 1D
// weights, so this equals the horizontal pass followed by the vertical one.
float3 blurPost(float2 uv)
{
    float3 sum = 0.0;
    for (uint j = 0; j < blurCountY; j++)
    {
        float4 packedY = blurTapsY[j / 2];
        float2 tapY = (j % 2) == 0 ? packedY.xy : packedY.zw;
        float3 row = 0.0;
        for (uint i = 0; i < blurCount; i++)
        {
            float4 packedX = blurTaps[i / 2];
            float2 tapX = (i % 2) == 0 ? packedX.xy : packedX.zw;
            row += tapX.x * source.SampleLevel(sourceSampler, uv + float2(tapX.y, tapY.y) * sourceSize.zw, 0.0).rgb;
        }
        sum += tapY.x * row;
    }
    return sum * blurNorm * blurNormY;
}
