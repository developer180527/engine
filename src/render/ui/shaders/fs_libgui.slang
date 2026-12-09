// libgui's mesh on bgfx, fragment stage: libgui_ui.slang at bgfx's bindings
// (s_tex at stage 0).
import libgui_ui;

[[vk::binding(1, 0)]] cbuffer UniformBlock : register(b0) {
    float4 u_globals;   // xy screen size (logical px), z scale, w 1: linear output
};
[[vk::binding(2, 0)]] Texture2D s_texTexture : register(t0);
[[vk::binding(18, 0)]] SamplerState s_texSampler : register(s0);

float4 main(UiVaryings v) : SV_Target {
    return uiFragment(u_globals, s_texTexture, s_texSampler, v);
}
