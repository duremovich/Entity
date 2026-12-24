/**
 * ImGui's vertices, for D3D12Renderer::beginPicture.
 */
cbuffer Projection : register(b0) {
    float2 scale;
    float2 offset;
};

struct VSIn  { float2 pos : POSITION; float2 uv : TEXCOORD0; float4 col : COLOR0; };
struct VSOut { float4 pos : SV_POSITION; float4 col : COLOR0; float2 uv : TEXCOORD0; };

VSOut VSMain(VSIn i) {
    VSOut o;
    o.pos = float4(i.pos * scale + offset, 0.0, 1.0);
    o.col = i.col;
    o.uv  = i.uv;
    return o;
}
