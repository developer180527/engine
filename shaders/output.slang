// The output pass on wgpu (WO-146): the scene's linear HDR colour through
// shaders/output_pass.slang, which bgfx's fs_output.slang calls too. One
// triangle covering the target, no vertex buffer.
import output_pass;

struct Display {
    float4 params;   // x exposure, y tone mapper (0 none, 1 PBR Neutral), z grade on, w LUT size
    float4 lutMin;   // xyz: the LUT's DOMAIN_MIN
    float4 lutScale; // xyz: 1 / (DOMAIN_MAX - DOMAIN_MIN)
    float4 output;   // x encoding (0 SDR sRGB, 1 extended linear), y headroom, z unit scale
};

[[vk::binding(0, 0)]] ConstantBuffer<Display> display;
[[vk::binding(1, 0)]] Texture2D    hdr;
[[vk::binding(2, 0)]] SamplerState pointSampler;
[[vk::binding(3, 0)]] Texture3D    lut;          // an identity 2^3 when no grade is set
[[vk::binding(4, 0)]] SamplerState lutSampler;   // linear, clamped: the trilinear grade

struct VsOut {
    float4 position : SV_Position;
    float2 uv       : TEXCOORD0;
};

[shader("vertex")]
VsOut vsMain(uint i : SV_VertexID) {
    float2 p = float2(float((i << 1) & 2), float(i & 2));
    VsOut o;
    o.position = float4(p * 2.0 - 1.0, 0.0, 1.0);
    o.uv = float2(p.x, 1.0 - p.y);
    return o;
}

[shader("fragment")]
float4 fsMain(VsOut v) : SV_Target {
    return outputPass(hdr.Sample(pointSampler, v.uv), display.params, display.lutMin, display.lutScale,
                      display.output, lut, lutSampler);
}
