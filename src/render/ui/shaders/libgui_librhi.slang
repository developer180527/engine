// libgui's mesh on the librhi renderer (WO-153): libgui_ui.slang's code, as
// bgfx's ({vs,fs}_libgui.slang) and wgpu's (libgui.slang), with nothing bound.
// The vertices are a buffer pulled by index (libgui_check.h's table: 28
// floats, every attribute at an even float, so 14 float2s a vertex), the
// texture and its sampler bindless indices. User words: 0 the vertices, 1 the
// texture, 2 the sampler, 3..6 the globals (xy screen size in logical px, z
// scale, w 1: linear output), as float bits.
import libgui_ui;
import rhi.indirect;
import rhi.bindless;

static const uint kVertexFloat2s = 14;

float4 globals() {
    return float4(asfloat(rhi_userWord(3)), asfloat(rhi_userWord(4)), asfloat(rhi_userWord(5)),
                  asfloat(rhi_userWord(6)));
}

[shader("vertex")]
UiVaryings vsMain(uint id : SV_VertexID) {
    let vb = rhi_buffer<float2>(rhi_userWord(0));
    const uint b = rhi_vertexIndex(id) * kVertexFloat2s;
    // pos, local, uv, color, border, clip, params, halfSize, seg
    return uiVertex(globals(), vb[b + 0], vb[b + 1], vb[b + 2], float4(vb[b + 3], vb[b + 4]),
                    float4(vb[b + 5], vb[b + 6]), float4(vb[b + 7], vb[b + 8]), float4(vb[b + 9], vb[b + 10]),
                    vb[b + 11], float4(vb[b + 12], vb[b + 13]));
}

[shader("fragment")]
float4 fsMain(UiVaryings v) : SV_Target {
    return uiFragment(globals(), rhi_texture(rhi_userWord(1)), rhi_sampler(rhi_userWord(2)), v);
}
