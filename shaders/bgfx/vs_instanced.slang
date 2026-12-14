// The standard program's vertex shader on bgfx for a run of instances: the
// model matrix is the instance data's four columns (i_data0..3, filled by
// bgfx::allocInstanceDataBuffer), so a run is one draw and sets no uniform
// per object: per-draw uniforms land in bgfx's Metal scratch buffer, a fixed
// 8 MB with no bounds check.
import surface;
import varyings;

[[vk::binding(0, 0)]] cbuffer UniformBlock : register(b0) {
    float4 u_viewProj[4];
};

struct VsIn {
    float3 a_position  : POSITION;
    float3 a_normal    : NORMAL;
    float4 a_tangent   : TANGENT;
    float2 a_texcoord0 : TEXCOORD0;
    float4 i_data0     : TEXCOORD31;   // bgfx's instance semantics: TEXCOORD31 down (BGFX_CONFIG_INSTANCE_DATA_FIRST_TEXCOORD).
                                      // D3D matches them by name: TEXCOORD7, bgfx's old first, failed every
                                      // instanced pipeline on D3D12 (WO-157); the other backends map by name.
    float4 i_data1     : TEXCOORD30;
    float4 i_data2     : TEXCOORD29;
    float4 i_data3     : TEXCOORD28;
};

[shader("vertex")]
SurfaceVaryings main(VsIn i) {
    float4 model[4] = { i.i_data0, i.i_data1, i.i_data2, i.i_data3 };
    WorldVertex w = toWorld(model, u_viewProj, float4(i.a_position, 1.0), i.a_normal, i.a_tangent);
    SurfaceVaryings o;
    o.position = w.position;
    o.v_worldPos = w.worldPos;
    o.v_worldNormal = w.worldNormal;
    o.v_worldTangent = w.worldTangent;
    o.v_texcoord0 = i.a_texcoord0;
    return o;
}
