// One triangle over the whole screen texture.
struct Output
{
    float4 position : SV_Position;
    float2 screen : TEXCOORD0;  // 0..1 across the screen
};

Output main(uint id : SV_VertexID)
{
    float2 corner = float2((id << 1) & 2, id & 2);
    Output output;
    output.position = float4(corner.x * 2.0 - 1.0, 1.0 - corner.y * 2.0, 0.0, 1.0);
    output.screen = corner;
    return output;
}
