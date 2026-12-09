// The wgpu renderer's first shader (WO-146): one triangle from the vertex
// index, no buffers and no bindings. Slang (DR-0013), compiled to WGSL when
// the engine builds (engine_slang_wgsl_header) and, through a .shader that
// names it, by the shader cooker. The red vertex is on top; wgpu_renderer_test
// reads the pixels.
struct VsOut {
    float4 position : SV_Position;
    float3 colour   : COLOR;
};

[shader("vertex")]
VsOut vsMain(uint i : SV_VertexID) {
    float2 p[3] = { float2(0.0, 0.7), float2(-0.7, -0.6), float2(0.7, -0.6) };
    float3 c[3] = { float3(1.0, 0.2, 0.2), float3(0.2, 1.0, 0.2), float3(0.2, 0.2, 1.0) };
    VsOut o;
    o.position = float4(p[i], 0.0, 1.0);
    o.colour   = c[i];
    return o;
}

[shader("fragment")]
float4 fsMain(VsOut v) : SV_Target {
    return float4(v.colour, 1.0);
}
