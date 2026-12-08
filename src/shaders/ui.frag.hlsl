// RmlUi geometry: the vertex color times the nearest texel. Untextured geometry gets a white 1x1 texture.
Texture2D<float4> image : register(t0, space2);
SamplerState imageSampler : register(s0, space2);

float4 main(float4 position : SV_Position, float4 color : TEXCOORD0, float2 uv : TEXCOORD1) : SV_Target
{
    uint width, height;
    image.GetDimensions(width, height);
    int2 size = int2(width, height);
    int2 texel = clamp(int2(floor(uv * float2(size))), int2(0, 0), size - 1);
    return color * image.Load(int3(texel, 0));
}
