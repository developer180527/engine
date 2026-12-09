// libgui's mesh on the wgpu renderer (WO-148): libgui_ui.slang's code at
// wgpu's bindings. bgfx draws the same code ({vs,fs}_libgui.slang).
import libgui_ui;

struct Globals {
    float4 g;   // xy screen size (logical px), z scale, w 1: linear output
};

[[vk::binding(0, 0)]] ConstantBuffer<Globals> globals;
[[vk::binding(0, 1)]] Texture2D tex;
[[vk::binding(1, 1)]] SamplerState texSampler;

// libgui's mesh vertex, attribute by attribute (libgui_check.h's table), at
// WGSL locations 0 to 8 in that order: slangc numbers a vertex input by its
// semantic's index (it ignores vk::location for WGSL), so they are TEXCOORD0
// to TEXCOORD8, and wgpu_ui.cpp lays the buffer out the same way.
struct VsIn {
    float2 pos         : TEXCOORD0;
    float2 local       : TEXCOORD1;
    float2 uv          : TEXCOORD2;
    float4 color       : TEXCOORD3;
    float4 borderColor : TEXCOORD4;
    float4 clip        : TEXCOORD5;
    float4 params      : TEXCOORD6;
    float2 halfSize    : TEXCOORD7;
    float4 seg         : TEXCOORD8;
};

[shader("vertex")]
UiVaryings vsMain(VsIn i) {
    return uiVertex(globals.g, i.pos, i.local, i.uv, i.color, i.borderColor, i.clip, i.params, i.halfSize, i.seg);
}

[shader("fragment")]
float4 fsMain(UiVaryings v) : SV_Target {
    return uiFragment(globals.g, tex, texSampler, v);
}
