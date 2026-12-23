/**
 * Composite Pixel Shader
 *
 * Samples a layer texture, applies opacity, and outputs PREMULTIPLIED color.
 * Every fixed-function blend PSO that uses this shader expects that (source
 * factor ONE for Normal / Add / Screen), so alpha is applied exactly once.
 */

#include "common.hlsli"

// Texture and sampler
Texture2D layerTexture : register(t0);
SamplerState samplerState : register(s0);

float4 PSMain(PSInput input) : SV_TARGET {
    // Straight alpha, whatever the texture stores (see sampleLayerTexture).
    float4 color = sampleLayerTexture(layerTexture, samplerState, input.texCoord);
    color.a *= opacity;
    color.rgb *= color.a;
    return color;
}
