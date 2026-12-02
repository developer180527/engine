$input v_color0, v_texcoord0

// The editor's copy of bgfx's examples/common/imgui/fs_ocornut_imgui.sc
// (bgfx fe3f08fb0), kept under the same name so the embedded-shader table
// (imgui_shader_blobs.h) is unchanged. The only difference is in
// imgui_output.sh beside it: see there.

#include "common.sh"
#include "imgui_output.sh"

SAMPLER2D(s_tex, 0);

void main()
{
	vec4 texel = texture2D(s_tex, v_texcoord0);
	vec4 color = texel * v_color0;
	gl_FragColor = vec4(imguiOutput(color.xyz), color.w);
}
