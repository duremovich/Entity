// Mesh triangle vertex shader: IRenderer::drawMeshTriangles.
// With the real w the rasterizer maps the texture with perspective.

struct ProjectedVertex {
    float2 ndc;
    float  w;
    float2 uv;
};
StructuredBuffer<ProjectedVertex> g_vertices : register(t1);

void VSMain(uint vid : SV_VertexID,
            out float4 pos : SV_Position,
            out float2 uv  : TEXCOORD0)
{
    const ProjectedVertex v = g_vertices[vid];
    pos = float4(v.ndc * v.w, 0.5 * v.w, v.w);
    uv  = v.uv;
}
