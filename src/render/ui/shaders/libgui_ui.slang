// libgui's ui.wgsl for its triangle form (libgui_enable_mesh), contract 5:
// the code both renderers draw libgui's vertices with (WO-147). wgpu's
// entry points are libgui.slang beside this; bgfx's are {vs,fs}_libgui.slang.
// render/ui/libgui_check.h holds the contract and the vertex layout.
//
// Each vertex carries the fragment stage's inputs, computed on the CPU (quads
// turned, triangles padded), so the vertex stage only moves pos (logical px,
// top-left origin) into clip space and passes the rest. Everything but the
// position, local, uv and colour is flat, as in ui.wgsl: a triangle's corners
// ride in seg and border, and two triangles sharing an edge must see
// bit-identical corners.
//
// Output is PREMULTIPLIED; colours arrive sRGB-encoded and go to a UNORM
// target as they are (libgui.h's render contract). Glyphs and images use the
// hardware's bilinear filter with clamp-to-edge, which the contract allows in
// place of ui.wgsl's manual one; a straight-alpha image filters by hand,
// premultiplying each texel first. Kinds (params.w): 0 shape, 1 glyph, 2
// image, 3 line, 4 triangle.
//
// g is the globals: xy screen size (logical px), z scale, and the engine's
// addition, off for the screen: w = 1 writes LINEAR colour, for a target the
// scene samples as sRGB (a UI panel in the world).
import colour;

struct UiVaryings {
    float4 position                    : SV_Position;
    float4 worldLocal                  : TEXCOORD0;
    float2 uv                          : TEXCOORD1;
    float4 color                       : COLOR0;
    nointerpolation float4 clip        : TEXCOORD2;
    nointerpolation float4 params      : TEXCOORD3;
    nointerpolation float2 halfSize    : TEXCOORD4;
    nointerpolation float4 border      : TEXCOORD5;
    nointerpolation float4 seg         : TEXCOORD6;
};

UiVaryings uiVertex(float4 g, float2 pos, float2 local, float2 uv, float4 color, float4 borderColor,
                    float4 clip, float4 params, float2 halfSize, float4 seg) {
    UiVaryings o;
    o.position = float4(pos.x / g.x * 2.0 - 1.0, 1.0 - pos.y / g.y * 2.0, 0.0, 1.0);
    o.worldLocal = float4(pos, local);
    o.uv = uv;
    o.color = color;
    o.border = borderColor;
    o.clip = clip;
    o.params = params;
    o.halfSize = halfSize;
    o.seg = seg;
    return o;
}

float sdSegment(float2 p, float2 a, float2 b) {
    float2 pa = p - a;
    float2 ba = b - a;
    float h = clamp(dot(pa, ba) / max(dot(ba, ba), 1e-6), 0.0, 1.0);
    return length(pa - ba * h);
}

float sdRoundRect(float2 p, float2 b, float r) {
    float2 q = abs(p) - b + float2(r);
    return length(max(q, float2(0.0))) + min(max(q.x, q.y), 0.0) - r;
}

float4 premul(float4 c) { return float4(c.rgb * c.a, c.a); }

// render_contract::triangle_edge: one edge's coverage. The endpoints are put
// in a fixed order so two triangles sharing an edge compute the same number
// with opposite signs; a pixel centre exactly on an inner edge goes to the
// triangle running along it downward (or leftward). An outline edge is
// anti-aliased instead.
float triangleEdge(float2 p, float2 a, float2 b, bool outer, float aa) {
    float2 lo = a;
    float2 hi = b;
    float sgn = 1.0;
    if (b.x < a.x || (b.x == a.x && b.y < a.y)) { lo = b; hi = a; sgn = -1.0; }
    float2 d = hi - lo;
    float e = sgn * (d.x * (p.y - lo.y) - d.y * (p.x - lo.x));
    if (outer) {
        float len = max(sqrt(d.x * d.x + d.y * d.y), 1e-12);
        return clamp(0.5 + e / (len * aa), 0.0, 1.0);
    }
    if (e > 0.0) return 1.0;
    if (e < 0.0) return 0.0;
    float2 dir = b - a;
    return (dir.y > 0.0 || (dir.y == 0.0 && dir.x < 0.0)) ? 1.0 : 0.0;
}

// Bilinear with clamp-to-edge over premultiplied texels, for a straight-alpha
// image: premultiplying after filtering bleeds transparent texels' colour
// (usually black) into every edge.
float4 sampleBilinearPremul(Texture2D tex, float2 uv) {
    uint w, h;
    tex.GetDimensions(w, h);
    int2 dim = int2(int(w), int(h));
    float2 p = uv * float2(dim) - 0.5;
    float2 f = frac(p);
    int2 i = int2(floor(p));
    int2 hi = dim - int2(1, 1);
    float4 a = premul(tex.Load(int3(clamp(i,              int2(0, 0), hi), 0)));
    float4 b = premul(tex.Load(int3(clamp(i + int2(1, 0), int2(0, 0), hi), 0)));
    float4 c = premul(tex.Load(int3(clamp(i + int2(0, 1), int2(0, 0), hi), 0)));
    float4 d = premul(tex.Load(int3(clamp(i + int2(1, 1), int2(0, 0), hi), 0)));
    return lerp(lerp(a, b, f.x), lerp(c, d, f.x), f.y);
}

// What goes to the target: as computed for the screen; for an sRGB texture,
// linear (premultiplied: decode the colour, not the product).
float4 toTarget(float4 g, float4 c) {
    if (g.w > 0.5 && c.a > 0.0)
        c.rgb = srgbToLinear(c.rgb / c.a) * c.a;
    return c;
}

// A pixel of libgui's mesh; discards outside the clip rectangle.
float4 uiFragment(float4 g, Texture2D tex, SamplerState texSampler, UiVaryings v) {
    float2 world = v.worldLocal.xy;
    float2 local = v.worldLocal.zw;
    if (world.x < v.clip.x || world.y < v.clip.y || world.x > v.clip.z || world.y > v.clip.w)
        discard;

    float kind = floor(v.params.w + 0.5);
    float aa = 1.0 / g.z;

    // Sampled before any branch: WGSL wants implicit-derivative sampling in
    // uniform control flow, and the kinds differ per triangle.
    float4 sampled = tex.Sample(texSampler, v.uv);

    if (kind == 4.0) {                                    // KIND_TRIANGLE
        // The pixel centre (top-left origin on wgpu), not the interpolated
        // world position: two triangles sharing an edge interpolate from
        // different corners and land a last bit apart.
        float2 p = v.position.xy / g.z;
        float edges = floor(v.border.z + 0.5);
        bool e0 = (edges - 2.0 * floor(edges / 2.0)) >= 1.0;
        float e1v = floor(edges / 2.0);
        bool e1 = (e1v - 2.0 * floor(e1v / 2.0)) >= 1.0;
        bool e2 = floor(edges / 4.0) >= 1.0;
        float2 a = v.seg.xy;
        float2 b = v.seg.zw;
        float2 c = v.border.xy;
        float cov = triangleEdge(p, a, b, e0, aa);
        cov = min(cov, triangleEdge(p, b, c, e1, aa));
        cov = min(cov, triangleEdge(p, c, a, e2, aa));
        return toTarget(g, premul(v.color) * cov);
    }
    if (kind == 3.0) {                                    // KIND_LINE
        float d = sdSegment(world, v.seg.xy, v.seg.zw) - v.params.x;
        // Dashes: params.y on, params.z off, border.x into the pattern at
        // seg.xy. Signed distance along the line to the nearest dash end,
        // intersected with the capsule: square, anti-aliased dash ends.
        float on = v.params.y;
        float off = v.params.z;
        if (on > 0.0 && off > 0.0) {
            float2 ba = v.seg.zw - v.seg.xy;
            float len = max(length(ba), 1e-6);
            float s = dot(world - v.seg.xy, ba) / len + v.border.x;
            float period = on + off;
            float m = s - floor(s / period) * period;
            float along = (m < on) ? -min(m, on - m) : min(m - on, period - m);
            d = max(d, along);
        }
        return toTarget(g, premul(v.color) * clamp(0.5 - d / aa, 0.0, 1.0));
    }
    if (kind == 2.0) {                                    // KIND_IMAGE
        float r = min(v.params.x, min(v.halfSize.x, v.halfSize.y));
        float m = clamp(0.5 - sdRoundRect(local, v.halfSize, r) / aa, 0.0, 1.0);
        // params.y: 0 ignores the texture's alpha, 1 premultiplied, 2 straight.
        float mode = floor(v.params.y + 0.5);
        if (mode == 0.0)
            return toTarget(g, premul(float4(sampled.rgb * v.color.rgb, v.color.a)) * m);
        float4 s = (mode == 2.0) ? sampleBilinearPremul(tex, v.uv) : sampled;
        return toTarget(g, float4(s.rgb * v.color.rgb * v.color.a, s.a * v.color.a) * m);
    }
    if (kind == 1.0)                                      // KIND_GLYPH
        return toTarget(g, premul(v.color) * sampled.r);

    // KIND_SHAPE
    float r = min(v.params.x, min(v.halfSize.x, v.halfSize.y));
    float soft = v.params.z + aa;
    float d = sdRoundRect(local, v.halfSize, r);
    float fill = 1.0 - smoothstep(-soft * 0.5, soft * 0.5, d);
    float4 col = premul(v.color);
    float bw = v.params.y;
    if (bw > 0.0) {
        float inner = sdRoundRect(local, v.halfSize - float2(bw), max(r - bw, 0.0));
        col = lerp(col, premul(v.border), smoothstep(-aa * 0.5, aa * 0.5, inner));
    }
    return toTarget(g, col * fill);
}
