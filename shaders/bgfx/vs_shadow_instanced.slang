// The shadow pass on bgfx for a run of instances (vs_instanced.slang's data).
import surface;

[[vk::binding(0, 0)]] cbuffer UniformBlock : register(b0) {
    float4 u_viewProj[4];
};

struct VsIn {
    float3 a_position : POSITION;
    float4 i_data0    : TEXCOORD7;
    float4 i_data1    : TEXCOORD6;
    float4 i_data2    : TEXCOORD5;
    float4 i_data3    : TEXCOORD4;
};

[shader("vertex")]
float4 main(VsIn i) : SV_Position {
    float4 model[4] = { i.i_data0, i.i_data1, i.i_data2, i.i_data3 };
    return apply(u_viewProj, apply(model, float4(i.a_position, 1.0)));
}
