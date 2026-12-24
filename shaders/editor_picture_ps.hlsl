/**
 * A compose target drawn by ImGui (D3D12Renderer::beginPicture).
 * Compose targets are premultiplied, so ignoring their alpha shows them over
 * black, as a screen does.
 */
#include "editor_display.hlsli"

Texture2D    g_tex : register(t0);
SamplerState g_smp : register(s0);

struct PSIn { float4 pos : SV_POSITION; float4 col : COLOR0; float2 uv : TEXCOORD0; };

float4 PSMain(PSIn i) : SV_TARGET {
    return float4(toEditorDisplay(g_tex.Sample(g_smp, i.uv).rgb), 1.0) * i.col;
}
