/**
 * Compose targets hold linear light; the editor window shows display values.
 * Everything in the editor that draws one goes through this, with the same OCIO
 * transform as the output windows, so the stage looks like the projector.
 *
 * ENTITY_OCIO_DISPLAY_FN: see display_output.hlsli. Without it, plain sRGB.
 */
#ifndef ENTITY_EDITOR_DISPLAY_HLSLI
#define ENTITY_EDITOR_DISPLAY_HLSLI

float3 toEditorDisplay(float3 rgb) {
#ifdef ENTITY_OCIO_DISPLAY_FN
    return ENTITY_OCIO_DISPLAY_FN(float4(rgb, 1.0)).rgb;
#else
    rgb = max(rgb, 0.0);
    return select(rgb <= 0.0031308, 12.92 * rgb, 1.055 * pow(rgb, 1.0 / 2.4) - 0.055);
#endif
}

#endif
