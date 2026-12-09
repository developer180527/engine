// The editor's ImGui renderer on bgfx, vertex stage: ImGui's vertices (pixel
// position, uv, colour) through the view's orthographic projection.
[[vk::binding(0, 0)]] cbuffer UniformBlock : register(b0) {
    float4 u_viewProj[4];   // bgfx's predefined uniform, as columns
};

struct VsIn {
    float2 a_position  : POSITION;
    float2 a_texcoord0 : TEXCOORD0;
    float4 a_color0    : COLOR0;
};

struct VsOut {
    float4 position    : SV_Position;
    float4 v_color0    : COLOR0;
    float2 v_texcoord0 : TEXCOORD0;
};

VsOut main(VsIn i) {
    VsOut o;
    float4 p = u_viewProj[0] * i.a_position.x + u_viewProj[1] * i.a_position.y + u_viewProj[3];
    o.position = float4(p.xy, 0.0, 1.0);
    o.v_color0 = i.a_color0;
    o.v_texcoord0 = i.a_texcoord0;
    return o;
}
