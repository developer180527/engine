// libgui's mesh on bgfx, vertex stage: libgui_ui.slang at bgfx's bindings
// and attribute names (libgui_bgfx.cpp's layout, libgui_check.h's order).
import libgui_ui;

[[vk::binding(0, 0)]] cbuffer UniformBlock : register(b0) {
    float4 u_globals;   // xy screen size (logical px), z scale, w 1: linear output
};

struct VsIn {
    float2 a_position  : POSITION;
    float2 a_texcoord0 : TEXCOORD0;
    float2 a_texcoord1 : TEXCOORD1;
    float4 a_color0    : COLOR0;
    float4 a_color1    : COLOR1;
    float4 a_texcoord2 : TEXCOORD2;
    float4 a_texcoord3 : TEXCOORD3;
    float2 a_texcoord4 : TEXCOORD4;
    float4 a_texcoord5 : TEXCOORD5;
};

UiVaryings main(VsIn i) {
    return uiVertex(u_globals, i.a_position, i.a_texcoord0, i.a_texcoord1, i.a_color0, i.a_color1,
                    i.a_texcoord2, i.a_texcoord3, i.a_texcoord4, i.a_texcoord5);
}
