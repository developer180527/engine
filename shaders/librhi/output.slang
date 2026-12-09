// The output pass on librhi (WO-090): the scene's linear HDR colour through
// shaders/output_pass.slang, which bgfx's and wgpu's output passes call too.
// One triangle covering the target, no vertex buffer, no bindings: the HDR
// target, the LUT and their samplers are bindless indices (user words 0..3),
// the display's constants a buffer's (word 4).
import output_pass;
import rhi.indirect;
import rhi.bindless;

struct Display {
    float4 params;   // x exposure, y tone mapper (0 none, 1 PBR Neutral), z grade on, w LUT size
    float4 lutMin;   // xyz: the LUT's DOMAIN_MIN
    float4 lutScale; // xyz: 1 / (DOMAIN_MAX - DOMAIN_MIN)
    float4 output;   // x encoding (0 SDR sRGB, 1 extended linear), y headroom, z unit scale
};

struct VsOut {
    float4 position : SV_Position;
    float2 uv       : TEXCOORD0;
};

[shader("vertex")]
VsOut vsMain(uint id : SV_VertexID) {
    uint i = rhi_vertexIndex(id);
    float2 p = float2(float((i << 1) & 2), float(i & 2));
    VsOut o;
    o.position = float4(p * 2.0 - 1.0, 0.0, 1.0);
    o.uv = float2(p.x, 1.0 - p.y);
    return o;
}

[shader("fragment")]
float4 fsMain(VsOut v) : SV_Target {
    Display d = rhi_buffer<Display>(rhi_userWord(4))[0];
    float4 hdr = rhi_texture(rhi_userWord(0)).Sample(rhi_sampler(rhi_userWord(1)), v.uv);
    return outputPass(hdr, d.params, d.lutMin, d.lutScale, d.output,
                      rhi_resource<Texture3D>(rhi_userWord(2)), rhi_sampler(rhi_userWord(3)));
}
