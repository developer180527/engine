$input v_worldLocal, v_uv, v_color, v_clip, v_params, v_half, v_border, v_seg
#include <bgfx_shader.sh>

// libgui's ui.wgsl fs_main, contract 5 (libgui_contract_version(); the
// renderer refuses any other). Output is PREMULTIPLIED; colours arrive
// sRGB-encoded and go to a UNORM target as they are (libgui.h's render
// contract). Glyphs and images use the hardware's bilinear filter with
// clamp-to-edge, which the contract allows in place of ui.wgsl's manual one;
// a straight-alpha image filters by hand, premultiplying each texel first.
//
// Kinds (params.w): 0 shape, 1 glyph, 2 image, 3 line, 4 triangle.
//
// One engine addition, off for the screen: u_globals.w = 1 writes LINEAR
// colour, for a target the scene samples as sRGB (a UI panel in the world,
// WO-067). The GPU encodes it on the way into the sRGB target and decodes it
// on the way out, so the panel's material sees the colours libgui meant.
uniform vec4 u_globals;   // xy screen size (logical px), z scale, w 1: linear output
SAMPLER2D(s_tex, 0);

float sdSegment(vec2 p, vec2 a, vec2 b) {
    vec2 pa = p - a;
    vec2 ba = b - a;
    float h = clamp(dot(pa, ba) / max(dot(ba, ba), 1e-6), 0.0, 1.0);
    return length(pa - ba * h);
}

float sdRoundRect(vec2 p, vec2 b, float r) {
    vec2 q = abs(p) - b + vec2_splat(r);
    return length(max(q, vec2_splat(0.0))) + min(max(q.x, q.y), 0.0) - r;
}

vec4 premul(vec4 c) { return vec4(c.rgb * c.a, c.a); }

// render_contract::triangle_edge: one edge's coverage. The endpoints are put
// in a fixed order so two triangles sharing an edge compute the same number
// with opposite signs; a pixel centre exactly on an inner edge goes to the
// triangle running along it downward (or leftward). An outline edge is
// anti-aliased instead.
float triangleEdge(vec2 p, vec2 a, vec2 b, bool outer, float aa) {
    vec2 lo = a;
    vec2 hi = b;
    float sgn = 1.0;
    if (b.x < a.x || (b.x == a.x && b.y < a.y)) { lo = b; hi = a; sgn = -1.0; }
    vec2 d = hi - lo;
    float e = sgn * (d.x * (p.y - lo.y) - d.y * (p.x - lo.x));
    if (outer) {
        float len = max(sqrt(d.x * d.x + d.y * d.y), 1e-12);
        return clamp(0.5 + e / (len * aa), 0.0, 1.0);
    }
    if (e > 0.0) return 1.0;
    if (e < 0.0) return 0.0;
    vec2 dir = b - a;
    return (dir.y > 0.0 || (dir.y == 0.0 && dir.x < 0.0)) ? 1.0 : 0.0;
}

// Bilinear with clamp-to-edge over premultiplied texels, for a straight-alpha
// image: premultiplying after filtering bleeds transparent texels' colour
// (usually black) into every edge.
vec4 sampleBilinearPremul(vec2 uv) {
    ivec2 dim = textureSize(s_tex, 0);
    vec2 p = uv * vec2(dim) - 0.5;
    vec2 f = fract(p);
    ivec2 i = ivec2(floor(p));
    ivec2 hi = dim - ivec2(1, 1);
    vec4 a = premul(texelFetch(s_tex, clamp(i,               ivec2(0, 0), hi), 0));
    vec4 b = premul(texelFetch(s_tex, clamp(i + ivec2(1, 0), ivec2(0, 0), hi), 0));
    vec4 c = premul(texelFetch(s_tex, clamp(i + ivec2(0, 1), ivec2(0, 0), hi), 0));
    vec4 d = premul(texelFetch(s_tex, clamp(i + ivec2(1, 1), ivec2(0, 0), hi), 0));
    return mix(mix(a, b, f.x), mix(c, d, f.x), f.y);
}

// The sRGB decode (shaders/colour.sh's, kept here so this port includes none
// of the engine's shaders).
vec3 uiSrgbToLinear(vec3 c) {
    vec3 lo = c / 12.92;
    vec3 hi = pow((max(c, vec3_splat(0.0)) + 0.055) / 1.055, vec3_splat(2.4));
    return mix(lo, hi, step(vec3_splat(0.04045), c));
}

// What goes to the target: as computed for the screen; for an sRGB texture,
// linear (premultiplied: decode the colour, not the product).
vec4 toTarget(vec4 c) {
    if (u_globals.w > 0.5 && c.a > 0.0)
        c.rgb = uiSrgbToLinear(c.rgb / c.a) * c.a;
    return c;
}

void main() {
    vec2 world = v_worldLocal.xy;
    vec2 local = v_worldLocal.zw;
    if (world.x < v_clip.x || world.y < v_clip.y || world.x > v_clip.z || world.y > v_clip.w)
        discard;

    float kind = floor(v_params.w + 0.5);
    float aa = 1.0 / u_globals.z;

    if (kind == 4.0) {                                    // KIND_TRIANGLE
        // The pixel centre, not the interpolated world position: two
        // triangles sharing an edge interpolate from different corners and
        // land a last bit apart. GL counts gl_FragCoord from the bottom.
        vec2 frag = gl_FragCoord.xy;
#if BGFX_SHADER_LANGUAGE_GLSL
        frag.y = u_viewRect.w - frag.y;
#endif
        vec2 p = frag / u_globals.z;
        float edges = floor(v_border.z + 0.5);
        bool e0 = mod(edges, 2.0) >= 1.0;
        bool e1 = mod(floor(edges / 2.0), 2.0) >= 1.0;
        bool e2 = floor(edges / 4.0) >= 1.0;
        vec2 a = v_seg.xy;
        vec2 b = v_seg.zw;
        vec2 c = v_border.xy;
        float cov = triangleEdge(p, a, b, e0, aa);
        cov = min(cov, triangleEdge(p, b, c, e1, aa));
        cov = min(cov, triangleEdge(p, c, a, e2, aa));
        gl_FragColor = toTarget(premul(v_color) * cov);
        return;
    }
    if (kind == 3.0) {                                    // KIND_LINE
        float d = sdSegment(world, v_seg.xy, v_seg.zw) - v_params.x;
        // Dashes: params.y on, params.z off, border.x into the pattern at
        // seg.xy. Signed distance along the line to the nearest dash end,
        // intersected with the capsule: square, anti-aliased dash ends.
        float on = v_params.y;
        float off = v_params.z;
        if (on > 0.0 && off > 0.0) {
            vec2 ba = v_seg.zw - v_seg.xy;
            float len = max(length(ba), 1e-6);
            float s = dot(world - v_seg.xy, ba) / len + v_border.x;
            float period = on + off;
            float m = s - floor(s / period) * period;
            float along = (m < on) ? -min(m, on - m) : min(m - on, period - m);
            d = max(d, along);
        }
        gl_FragColor = toTarget(premul(v_color) * clamp(0.5 - d / aa, 0.0, 1.0));
        return;
    }
    if (kind == 2.0) {                                    // KIND_IMAGE
        float r = min(v_params.x, min(v_half.x, v_half.y));
        float m = clamp(0.5 - sdRoundRect(local, v_half, r) / aa, 0.0, 1.0);
        // params.y: 0 ignores the texture's alpha, 1 premultiplied, 2 straight.
        float mode = floor(v_params.y + 0.5);
        if (mode == 0.0) {
            vec3 t = texture2D(s_tex, v_uv).rgb;
            gl_FragColor = toTarget(premul(vec4(t * v_color.rgb, v_color.a)) * m);
            return;
        }
        vec4 s = (mode == 2.0) ? sampleBilinearPremul(v_uv) : texture2D(s_tex, v_uv);
        gl_FragColor = toTarget(vec4(s.rgb * v_color.rgb * v_color.a, s.a * v_color.a) * m);
        return;
    }
    if (kind == 1.0) {                                    // KIND_GLYPH
        gl_FragColor = toTarget(premul(v_color) * texture2D(s_tex, v_uv).r);
        return;
    }

    // KIND_SHAPE
    float r = min(v_params.x, min(v_half.x, v_half.y));
    float soft = v_params.z + aa;
    float d = sdRoundRect(local, v_half, r);
    float fill = 1.0 - smoothstep(-soft * 0.5, soft * 0.5, d);
    vec4 col = premul(v_color);
    float bw = v_params.y;
    if (bw > 0.0) {
        float inner = sdRoundRect(local, v_half - vec2_splat(bw), max(r - bw, 0.0));
        col = mix(col, premul(v_border), smoothstep(-aa * 0.5, aa * 0.5, inner));
    }
    gl_FragColor = toTarget(col * fill);
}
