// The shadow pass on bgfx, one caster at a time: its depth from the light
// (u_viewProj is the light's on the shadow view).
import surface;

[[vk::binding(0, 0)]] cbuffer UniformBlock : register(b0) {
    float4 u_viewProj[4];
    float4 u_model[4];
};

[shader("vertex")]
float4 main(float3 a_position : POSITION) : SV_Position {
    return apply(u_viewProj, apply(u_model, float4(a_position, 1.0)));
}
