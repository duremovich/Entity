// Mesh triangle pixel shader.
// Samples the source texture using the rasterizer-interpolated UV (which is
// barycentric across the triangle — proper texture mapping, no bilinear
// approximation artifacts), then applies the same display step as
// mapping_surface_ps.

#include "display_output.hlsli"

Texture2D    g_tex : register(t0);
SamplerState g_samp : register(s0);

cbuffer MeshTrianglePixelConstants : register(b1) {
    float g_brightness;
    float g_gamma;
};

float4 PSMain(float4 pos : SV_Position,
              float2 uv  : TEXCOORD0) : SV_Target
{
    float4 color = g_tex.Sample(g_samp, uv);
    return float4(toDisplay(color.rgb, g_brightness, g_gamma), color.a);
}
