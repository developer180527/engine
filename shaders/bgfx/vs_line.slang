// Debug lines on bgfx: world-space positions and sRGB colours.
import surface;
import varyings;

[[vk::binding(0, 0)]] cbuffer UniformBlock : register(b0) {
    float4 u_viewProj[4];
};

struct VsIn {
    float3 a_position : POSITION;
    float4 a_color0   : COLOR0;
};

[shader("vertex")]
LineVaryings main(VsIn i) {
    LineVaryings o;
    o.position = apply(u_viewProj, float4(i.a_position, 1.0));
    o.v_color0 = i.a_color0;
    return o;
}
