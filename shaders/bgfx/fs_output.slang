// The output pass on bgfx (shaders/output_pass.slang): the scene's HDR target
// at stage 0, the grade LUT at stage 1.
import output_pass;

[[vk::binding(1, 0)]] cbuffer UniformBlock : register(b0) {
    float4 u_display;
    float4 u_lutMin;
    float4 u_lutScale;
    float4 u_output;
};
[[vk::binding(2, 0)]]  Texture2D    s_hdrTexture : register(t0);
[[vk::binding(18, 0)]] SamplerState s_hdrSampler : register(s0);
[[vk::binding(3, 0)]]  Texture3D    s_lutTexture : register(t1);
[[vk::binding(19, 0)]] SamplerState s_lutSampler : register(s1);

struct VsOut {
    float4 position    : SV_Position;
    float2 v_texcoord0 : TEXCOORD0;
};

[shader("fragment")]
float4 main(VsOut v) : SV_Target {
    float4 hdr = s_hdrTexture.Sample(s_hdrSampler, v.v_texcoord0);
    return outputPass(hdr, u_display, u_lutMin, u_lutScale, u_output, s_lutTexture, s_lutSampler);
}
