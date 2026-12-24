/**
 * Mapping Surface Common Structures
 * Shared between perspective warp vertex and pixel shaders
 */

// Vertex shader input (quad corner index)
struct MappingVSInput {
    float3 position : POSITION;
    float2 texCoord : TEXCOORD0;
};

// Vertex shader output / Pixel shader input
struct MappingPSInput {
    float4 position : SV_POSITION;
    // Perspective-correct UV: (u*q, v*q, q). PS divides xy/z to get the
    // projective texture coordinate. For a rectangle, q is constant and
    // the divide collapses to the naive UV. For a warped quad, this
    // eliminates the diagonal "paper fold" crease produced by the
    // rasterizer's affine attribute interpolation.
    float3 perspUV : TEXCOORD0;
    float3 surfaceUV : TEXCOORD1;  // UV within surface for soft edge calc, as perspUV
};

// Constant buffer for mapping surface properties
cbuffer MappingSurfaceConstants : register(b0) {
    // Corner positions in clip space (-1 to 1)
    // Order: TL, TR, BR, BL
    float4 corners[4];

    // Source UV coordinates per corner, plus per-corner q weight in .w:
    //   xy = source UV (0..1)
    //   w  = projective weight (q-trick, Heckbert). For a rectangle all
    //        four weights equal 2. For a keystoned quad they differ so
    //        that (u*q, v*q, q) linearly interpolated across the triangle
    //        and then divided in the PS reconstructs the correct
    //        projective sample coordinate.
    // Order: TL, TR, BR, BL
    float4 sourceUVs[4];

    // Soft edge amounts (0-1 range, percentage of surface)
    float softEdgeLeft;
    float softEdgeRight;
    float softEdgeTop;
    float softEdgeBottom;

    // Surface properties
    float brightness;
    float gamma;
    float opacity;
    float padding1;
};

/**
 * Compute soft edge multiplier based on position within surface.
 * Returns a value between 0 and 1 for edge blending.
 */
float computeSoftEdge(float2 uv) {
    float edge = 1.0f;

    // Left edge fade
    if (softEdgeLeft > 0.0f && uv.x < softEdgeLeft) {
        edge *= smoothstep(0.0f, softEdgeLeft, uv.x);
    }

    // Right edge fade
    if (softEdgeRight > 0.0f && uv.x > (1.0f - softEdgeRight)) {
        edge *= smoothstep(1.0f, 1.0f - softEdgeRight, uv.x);
    }

    // Top edge fade
    if (softEdgeTop > 0.0f && uv.y < softEdgeTop) {
        edge *= smoothstep(0.0f, softEdgeTop, uv.y);
    }

    // Bottom edge fade
    if (softEdgeBottom > 0.0f && uv.y > (1.0f - softEdgeBottom)) {
        edge *= smoothstep(1.0f, 1.0f - softEdgeBottom, uv.y);
    }

    // The fade is a share of the light: two projectors' halves add up to one.
    // It is applied to display values, which a projector turns into light with
    // a gamma of about 2.2.
    return pow(edge, 1.0f / 2.2f);
}
