$input a_position, a_texcoord0, a_texcoord1, a_color0, a_color1, a_texcoord2, a_texcoord3, a_texcoord4, a_texcoord5
$output v_worldLocal, v_uv, v_color, v_clip, v_params, v_half, v_border, v_seg
#include <bgfx_shader.sh>

// libgui's ui.wgsl for its triangle form (libgui_enable_mesh), contract 5.
// Each vertex already carries the fragment stage's inputs, computed on the
// CPU (quads turned, triangles padded), so this only moves pos (logical px,
// top-left origin) into clip space and passes the rest. Everything but the
// position, local, uv and colour is flat, as in ui.wgsl: a triangle's corners
// ride in v_seg and v_border, and two triangles sharing an edge must see
// bit-identical corners.
uniform vec4 u_globals;   // xy screen size (logical px), z scale

void main() {
    vec2 world = a_position;
    gl_Position = vec4(world.x / u_globals.x * 2.0 - 1.0,
                       1.0 - world.y / u_globals.y * 2.0, 0.0, 1.0);
    v_worldLocal = vec4(world, a_texcoord0);
    v_uv         = a_texcoord1;
    v_color      = a_color0;
    v_border     = a_color1;
    v_clip       = a_texcoord2;
    v_params     = a_texcoord3;
    v_half       = a_texcoord4;
    v_seg        = a_texcoord5;
}
