/**
 * Final color step for anything drawn to an output window: brightness, then
 * the OCIO display transform (when spliced in), then the gamma trim.
 * Shared by mapping_surface_ps and mesh_triangle_ps so a projector shows the
 * same color whether or not its screen has a mesh.
 *
 * ENTITY_OCIO_DISPLAY_FN is defined with -D by D3D12Renderer's runtime
 * compile, and the function source is prepended to the including shader.
 * Offline compilation leaves it undefined: gamma only.
 */
#ifndef ENTITY_DISPLAY_OUTPUT_HLSLI
#define ENTITY_DISPLAY_OUTPUT_HLSLI

float3 toDisplay(float3 rgb, float brightnessValue, float gammaValue) {
    rgb *= brightnessValue;
#ifdef ENTITY_OCIO_DISPLAY_FN
    rgb = ENTITY_OCIO_DISPLAY_FN(float4(rgb, 1.0)).rgb;
#endif
    if (gammaValue != 1.0f) {
        rgb = pow(abs(rgb), 1.0f / gammaValue);
    }
    return rgb;
}

#endif
