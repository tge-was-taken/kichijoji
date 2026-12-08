// CRT pass 11 (rgb), at the picture's size: the picture emitted only by R, G and B phosphor stripes (aperture grille)
// or slots (slot mask). Bright stripes widen, dark ones thin, highlights melt into one soft blob per triad; the light
// stays the same. Source is the beam image, sampled linearly.
#include "crt.hlsli"

float readChannel(float2 uv, int channel) { return max(source.SampleLevel(sourceSampler, uv, 0.0)[channel], 0.0); }

// Pixel-area average of a periodic horizontal dark gap of period p, divided by the open area's mean so constant light
// keeps its mean.
float getSlotEmission(float py, float phase, float p)
{
    float gap = clamp(slotGap, 0.0, 0.6);
    if (gap <= 0.0)
        return 1.0;
    float edge = clamp(slotEdge, 0.05, 1.0);
    float width = gap * p;
    float d = wrap(py - phase + 0.5 * p, p) - 0.5 * p;
    float area = 0.0;
    if (p * (1.0 - gap) >= 1.00001)
    {
        area = integrateStripe(d + 0.5, width, edge) - integrateStripe(d - 0.5, width, edge);
    }
    else
    {
        for (int j = -1; j <= 1; j++)
        {
            float q = d - float(j) * p;
            area += integrateStripe(q + 0.5, width, edge) - integrateStripe(q - 0.5, width, edge);
        }
    }
    float depth = clamp(slotDepth, 0.0, 1.0);
    return (1.0 - depth * clamp(area, 0.0, 1.0)) / (1.0 - depth * gap * (1.0 - 0.5 * edge));
}

// The pixel's place in the mask, for getStripeLight.
struct StripeRow
{
    float px;
    float y, widthRow;     // the row read, the row that sets the stripe width
    float pitch, e;
    bool slot;
    float2 gates;          // slot emission of even and odd columns
};

// Light of colour c's stripe in triad n inside this pixel (an area, not a point sample); the stripe carries its
// colour for the whole triad. Bright stripes widen, dark ones thin.
float getStripeLight(StripeRow row, int c, float n, float shift, float offset)
{
    float center = (n + offset) * row.pitch;
    float sx = row.px + (center + shift - row.px);
    float v = readChannel(float2(sx * outputSize.z, row.y), c);
    float vw = v;
    if (row.widthRow != row.y)
        vw = readChannel(float2(sx * outputSize.z, row.widthRow), c);
    float s = stripeDark + (stripeBright - stripeDark) * sqrt(clamp(vw, 0.0, 1.0));
    float w = (row.pitch / 3.0) * s;
    float d = row.px - center;
    float profile = integrateStripe(d + 0.5, w, row.e) - integrateStripe(d - 0.5, w, row.e);
    float gain = row.pitch / (w * (1.0 - 0.5 * row.e));
    float gate = row.slot ? (wrap(n, 2.0) < 1.0 ? row.gates.x : row.gates.y) : 1.0;
    return v * profile * gain * gate;
}

float4 main(float4 position : SV_Position) : SV_Target
{
    float2 uv = getTexCoord(position);
    float pitch = getTriadPitch(outputSize.y);
    float px = uv.x * outputSize.x;
    float y = uv.y;
    float gamePixel = outputSize.x / max(nativeSize.x, 1.0);
    float e = clamp(stripeEdge, 0.05, 1.0);
    float triad = floor(px / pitch);
    float3 stripes = 0.0;
    bool slot = maskType > 0.5;
    float2 gates = 1.0;
    float widthRow = y;  // the row that sets the stripe width
    if (slot)
    {
        float py = uv.y * outputSize.y;
        float p, phase;
        if (slotLock > 0.5)
        {
            // Slots follow the scanlines: one slot spans slot_lines scanlines, its gap in the seam between two, the
            // next column shifted by whole lines.
            float linePixels = outputSize.y / max(nativeSize.y, 1.0);
            float count = floor(clamp(slotLines, 2.0, 4.0) + 0.5);
            float adjust = clamp(slotAdjust, 0.5, 2.0);
            p = max(2.0, linePixels * count * adjust);
            phase = floor(count * 0.5 + 0.5) * linePixels * adjust;
            // Straight slot sides: the width comes from the scanline's brightest row.
            if (slotShape > 0.5)
                widthRow = (floor(py / linePixels) + 0.5) * linePixels * outputSize.w;
        }
        else
        {
            p = max(2.0, pitch * clamp(slotHeight, 0.75, 4.0));
            phase = 0.5 * p;
        }
        gates = float2(getSlotEmission(py, 0.0, p), getSlotEmission(py, phase, p));
    }
    StripeRow row;
    row.px = px;
    row.y = y;
    row.widthRow = widthRow;
    row.pitch = pitch;
    row.e = e;
    row.slot = slot;
    row.gates = gates;
    // A stripe adds 0 farther than half its widest width plus half a pixel. With the pitch at 3 px or more that is
    // under one pitch, so only the nearest stripe of each colour and, when that reach passes half a pitch, its two
    // neighbours can light this pixel.
    float reach = 0.5 * (pitch / 3.0) * max(stripeBright, stripeDark) + 0.5;
    bool neighbours = reach > 0.5 * pitch;
    for (int c = 0; c < 3; c++)
    {
        float shift = (float(c) - 1.0) * converge * gamePixel;  // R read a little left, B a little right
        float offset = (float(c) + 0.5) / 3.0;
        float n = floor(px / pitch - offset + 0.5);
        stripes[c] = getStripeLight(row, c, n, shift, offset);
        if (neighbours)
        {
            stripes[c] += getStripeLight(row, c, n - 1.0, shift, offset);
            stripes[c] += getStripeLight(row, c, n + 1.0, shift, offset);
        }
    }
    // Highlights melt into one soft glowing blob per triad, so bright areas keep the mask's rhythm.
    float sigma = max(meltBlob, 0.05) * pitch;
    float3 blobs = 0.0;
    int blobReach = min(int(ceil((4.0 * sigma + 0.5) / pitch)) + 1, 5);
    // A blob wider than 1.2 px takes its pixel area from the midpoint value and a second-order correction.
    bool cheap = sigma >= 1.2;
    float inverseSigma2 = 1.0 / (sigma * sigma);
    float norm = pitch * 0.39894228 / sigma;
    // Blobs farther than 4 sigma plus half a pixel add under 1e-4 of their light: skipped.
    float blobFar = 4.0 * sigma + 0.5;
    int firstBlob = max(int(ceil((px - blobFar) / pitch - 0.5) - triad), -blobReach);
    int lastBlob = min(int(floor((px + blobFar) / pitch - 0.5) - triad), blobReach);
    for (int di = firstBlob; di <= lastBlob; di++)
    {
        float center = (triad + float(di) + 0.5) * pitch;
        float3 color = max(readSource(float2((px + (center - px)) * outputSize.z, y)), 0.0);
        float g;
        if (cheap)
        {
            float q = (px - center) * (px - center) * inverseSigma2;
            g = norm * exp(-0.5 * q) * (1.0 + (q - 1.0) * inverseSigma2 * (1.0 / 24.0));
        }
        else
        {
            g = pitch * integrateNormal((px - 0.5 - center) / (1.41421356 * sigma),
                (px + 0.5 - center) / (1.41421356 * sigma));
        }
        float gate = 1.0;
        if (slot)
        {
            // Keep the column's phase but soften the gaps in the melted part.
            gate = lerp(wrap(triad + float(di), 2.0) < 1.0 ? gates.x : gates.y, 1.0, clamp(slotMelt, 0.0, 1.0));
        }
        blobs += color * g * gate;
    }
    float3 centerColor = readSource(uv);
    float brightness = max(centerColor.r, max(centerColor.g, centerColor.b));
    float k = clamp((brightness - meltStart) / max(meltEnd - meltStart, 0.01), 0.0, 1.0);
    k = k * k * (3.0 - 2.0 * k);
    float melt = meltDark + (meltBright - meltDark) * k;
    return float4(lerp(stripes, blobs, melt), 1.0);
}
