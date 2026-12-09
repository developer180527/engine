// Debug lines on librhi (WO-090), as wgpu's lines.slang and bgfx's
// {vs,fs}_line.slang: world positions through the frame's view-projection,
// the vertex colour authored as sRGB and decoded (colour.slang), so the output
// pass's encode gives back the colour picked. Drawn into the opaque pass's HDR
// target, depth-tested, not depth-written.
//
// No vertex buffer: the frame's lines are a buffer of render::LineVertex
// (debug_lines.h: three floats and four bytes), pulled by index. User words:
// 0 the frame (its first four float4s the view-projection's columns), 6 the
// lines, as the forward pass sets them for every pass.
import colour;
import surface;
import rhi.indirect;
import rhi.bindless;

struct VsOut {
    float4 position : SV_Position;
    float4 color    : COLOR0;
};

[shader("vertex")]
VsOut vsMain(uint id : SV_VertexID) {
    uint4 w = rhi_buffer<uint4>(rhi_userWord(6))[rhi_vertexIndex(id)];
    float4 viewProj[4];
    for (uint c = 0; c < 4; ++c) viewProj[c] = rhi_buffer<float4>(rhi_userWord(0))[c];
    VsOut o;
    o.position = apply(viewProj, float4(asfloat(w.xyz), 1.0));
    o.color = unpackUnorm4x8ToFloat(w.w);
    return o;
}

[shader("fragment")]
float4 fsMain(VsOut v) : SV_Target {
    return float4(srgbToLinear(v.color.rgb), v.color.a);
}
