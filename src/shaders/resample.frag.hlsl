// Copies VRAM between scales: an upload from the 1x staging texture into the target, or the target into the 1x
// readback texture. Each pixel takes the source pixel at its top left corner.
Texture2D<float4> source : register(t0, space2);
SamplerState sourceSampler : register(s0, space2);

cbuffer Resample : register(b0, space3)
{
    uint sourceScale;
    uint targetScale;
    uint quantize;  // the target holds 5 bits per channel: keep the top 5 of each 8-bit channel
};

float4 main(float4 position : SV_Position) : SV_Target
{
    int2 target = int2(position.xy);
    float4 value = source.Load(int3(target * int(sourceScale) / int(targetScale), 0));
    if (quantize == 0)
        return value;
    uint3 channels = uint3(round(value.rgb * 255.0)) >> 3;
    return float4(float3(channels) / 31.0, round(value.a));
}
