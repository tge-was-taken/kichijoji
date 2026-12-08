// RmlUi vertices, already in clip space.
struct Input
{
    float2 position : TEXCOORD0;
    float4 color : TEXCOORD1;  // premultiplied
    float2 uv : TEXCOORD2;
};

struct Output
{
    float4 position : SV_Position;
    float4 color : TEXCOORD0;
    float2 uv : TEXCOORD1;
};

Output main(Input input)
{
    Output output;
    output.position = float4(input.position, 0, 1);
    output.color = input.color;
    output.uv = input.uv;
    return output;
}
