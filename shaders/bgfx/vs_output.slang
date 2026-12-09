// The output pass's vertex shader on bgfx: a fullscreen triangle whose
// positions arrive already in clip space and whose UVs already account for
// the backend's texture origin (Renderer::submitOutput builds them), so a
// pass-through: no view transform is set on output views and none is wanted.
struct VsIn {
    float3 a_position  : POSITION;
    float2 a_texcoord0 : TEXCOORD0;
};
struct VsOut {
    float4 position    : SV_Position;
    float2 v_texcoord0 : TEXCOORD0;
};

[shader("vertex")]
VsOut main(VsIn i) {
    VsOut o;
    o.position = float4(i.a_position.xy, 0.0, 1.0);
    o.v_texcoord0 = i.a_texcoord0;
    return o;
}
