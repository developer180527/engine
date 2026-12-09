// The editor's ImGui renderer on bgfx, fragment stage: the texel times the
// vertex colour, passed through as ImGui made it (the editor draws to an
// 8-bit target, never in bgfx's HDR modes).
[[vk::binding(2, 0)]] Texture2D s_texTexture : register(t0);
[[vk::binding(18, 0)]] SamplerState s_texSampler : register(s0);

struct VsOut {
    float4 position    : SV_Position;
    float4 v_color0    : COLOR0;
    float2 v_texcoord0 : TEXCOORD0;
};

float4 main(VsOut v) : SV_Target {
    return s_texTexture.Sample(s_texSampler, v.v_texcoord0) * v.v_color0;
}
