// The standard program's vertex shader on bgfx, one draw at a time: the model
// matrix is bgfx's predefined u_model (shaders/surface.slang's toWorld).
import surface;
import varyings;

[[vk::binding(0, 0)]] cbuffer UniformBlock : register(b0) {
    float4 u_viewProj[4];   // bgfx's predefined, as four columns
    float4 u_model[4];
};

struct VsIn {
    float3 a_position  : POSITION;
    float3 a_normal    : NORMAL;
    float4 a_tangent   : TANGENT;
    float2 a_texcoord0 : TEXCOORD0;
};

[shader("vertex")]
SurfaceVaryings main(VsIn i) {
    WorldVertex w = toWorld(u_model, u_viewProj, float4(i.a_position, 1.0), i.a_normal, i.a_tangent);
    SurfaceVaryings o;
    o.position = w.position;
    o.v_worldPos = w.worldPos;
    o.v_worldNormal = w.worldNormal;
    o.v_worldTangent = w.worldTangent;
    o.v_texcoord0 = i.a_texcoord0;
    return o;
}
