// ── The standard surface, for both renderers (WO-147) ────────────────────────
// What the opaque pass computes per vertex and per pixel, once: bgfx's entry
// points (shaders/bgfx/{vs,fs}_*.slang) and wgpu's (shaders/standard.slang)
// differ only in where their data comes from (uniforms and instance data on
// bgfx, storage buffers indexed by instance on wgpu), which each gives
// through IScene.
//
// Matrices are four float4 COLUMNS in the engine's memory order (bx: the
// translation is floats 12..14), applied as columns, so no row/column-major
// convention of any compiler is involved.

static const int kMaxLights = 16;

float4 apply(float4 m[4], float4 v) { return m[0] * v.x + m[1] * v.y + m[2] * v.z + m[3] * v.w; }

// A vertex in the world: position, the cofactor normal (right under
// non-uniform scale, no inverse), the tangent the same way.
struct WorldVertex {
    float4 position;
    float3 worldPos;
    float3 worldNormal;
    float4 worldTangent;
};

// `position` is homogeneous: a skinned vertex keeps the w its blend gave.
WorldVertex toWorld(float4 model[4], float4 viewProj[4], float4 position, float3 normal, float4 tangent) {
    WorldVertex o;
    float4 world = apply(model, position);
    o.worldPos = world.xyz;
    o.position = apply(viewProj, world);
    float3 c0 = model[0].xyz, c1 = model[1].xyz, c2 = model[2].xyz;
    float3 n0 = cross(c1, c2), n1 = cross(c2, c0), n2 = cross(c0, c1);
    o.worldNormal = normalize(n0 * normal.x + n1 * normal.y + n2 * normal.z);
    float3 t = normalize(n0 * tangent.x + n1 * tangent.y + n2 * tangent.z);
    o.worldTangent = float4(t, tangent.w);
    return o;
}

// What a renderer gives the surface: the frame's lights and the shadow.
interface IScene {
    float4 camPos();
    float4 lightParams();        // x ambient, y light count
    float4 light(int i);         // packLights: [pos,type][rgb,intensity][dir,range][inner,outer,-,-]
    float4 shadowParams();       // x enabled, y bias, z texel, w the light's packed index
    float4 shadowMtx(int c);     // world -> shadow map (u, v, depth), column c
    float shadowDepth(int2 t);   // the map's depth at texel t
};

// 3 x 3 taps, each the nearest texel, clamped to the map, a slope-scaled
// bias. Loaded, not sampled: no sampler, and no derivative inside the light
// loop (D3D rejects a gradient there).
float sampleShadow<S : IScene>(S s, float3 worldPos, float NdotL) {
    float4 m[4] = { s.shadowMtx(0), s.shadowMtx(1), s.shadowMtx(2), s.shadowMtx(3) };
    float4 sc = apply(m, float4(worldPos, 1.0));
    float3 uv = sc.xyz / sc.w;
    if (uv.x < 0.0 || uv.x > 1.0 || uv.y < 0.0 || uv.y > 1.0 || uv.z > 1.0) return 1.0;
    float4 p = s.shadowParams();
    float bias = max(p.y * (1.0 - NdotL), p.y * 0.25);
    float texel = p.z;
    int size = int(1.0 / texel + 0.5);
    float vis = 0.0;
    for (int x = -1; x <= 1; ++x)
        for (int y = -1; y <= 1; ++y) {
            float2 at = (uv.xy + float2(x, y) * texel) * float(size);
            int2 t = clamp(int2(floor(at)), int2(0), int2(size - 1));
            vis += (uv.z - bias <= s.shadowDepth(t)) ? 1.0 : 0.0;
        }
    return vis / 9.0;
}

float distributionGGX(float NdotH, float roughness) {
    float a = roughness * roughness;
    float a2 = a * a;
    float d = NdotH * NdotH * (a2 - 1.0) + 1.0;
    return a2 / (3.14159265 * d * d + 0.0001);
}

float geometrySchlick(float NdotX, float roughness) {
    float r = roughness + 1.0;
    float k = (r * r) / 8.0;
    return NdotX / (NdotX * (1.0 - k) + k + 0.0001);
}

float3 fresnelSchlick(float cosTheta, float3 F0) {
    float f = pow(clamp(1.0 - cosTheta, 0.0, 1.0), 5.0);
    return F0 + (float3(1.0) - F0) * f;
}

// The material's inputs, as the renderer bound them.
struct Material {
    float4 colorFactor;
    float4 params;      // y roughness, z metallic (x, w reserved)
    float4 texFlags;    // x has base colour, y has normal map (what is bound, never authored)
};

// The lit colour; alpha below 0.01 is for the caller to discard. The textures
// are sampled by the caller, outside any branch: the renderer always binds
// one (white, flat normal), and texFlags says whether it MEANS anything.
float4 shadeSurface<S : IScene>(S s, Material m, float4 baseTex, float3 normalTex, float3 worldPos,
                                float3 worldNormal, float4 worldTangent) {
    float roughness = clamp(m.params.y, 0.045, 1.0);
    float metallic = m.params.z;
    float4 albedo = (m.texFlags.x > 0.5) ? baseTex * m.colorFactor : m.colorFactor;
    if (albedo.a < 0.01) return albedo;
    float3 base = albedo.rgb;

    float3 Ngeo = normalize(worldNormal);
    float3 N = Ngeo;
    if (m.texFlags.y > 0.5) {
        float3 Nts = normalTex * 2.0 - float3(1.0);
        float3 T = normalize(worldTangent.xyz);
        T = normalize(T - dot(T, Ngeo) * Ngeo);
        float3 B = cross(Ngeo, T) * worldTangent.w;
        N = normalize(T * Nts.x + B * Nts.y + Ngeo * Nts.z);
    }

    float3 V = normalize(s.camPos().xyz - worldPos);
    float NdotV = max(dot(N, V), 0.001);
    float3 F0 = lerp(float3(0.04), base, metallic);
    float4 lp = s.lightParams();
    float4 sp = s.shadowParams();

    int count = int(lp.y);
    float3 direct = float3(0.0);
    for (int i = 0; i < kMaxLights; ++i) {
        if (i >= count) break;
        float4 P = s.light(i * 4 + 0);    // xyz pos,   w type (0 directional, 1 point, 2 spot)
        float4 Co = s.light(i * 4 + 1);   // rgb color, w intensity
        float4 Dr = s.light(i * 4 + 2);   // xyz dir (toward the light, directional), w range
        float4 Sd = s.light(i * 4 + 3);   // x innerCos, y outerCos

        float3 L;
        float atten = 1.0;
        if (P.w < 0.5) {
            L = normalize(Dr.xyz);
        } else {
            float3 toL = P.xyz - worldPos;
            float dist = length(toL);
            L = toL / max(dist, 0.0001);
            float dr = dist / max(Dr.w, 0.0001);
            float win = clamp(1.0 - dr * dr * dr * dr, 0.0, 1.0);
            atten = (win * win) / (dist * dist + 1.0);
            if (P.w > 1.5) {
                float cone = clamp((dot(L, normalize(Dr.xyz)) - Sd.y) / max(Sd.x - Sd.y, 0.0001), 0.0, 1.0);
                atten *= cone * cone;
            }
        }

        float3 H = normalize(L + V);
        float NdotL = max(dot(N, L), 0.0);
        float vis = 1.0;
        if (sp.x > 0.5 && i == int(sp.w)) vis = sampleShadow(s, worldPos, NdotL);
        float NdotH = max(dot(N, H), 0.0);
        float HdotV = max(dot(H, V), 0.0);
        float D = distributionGGX(NdotH, roughness);
        float G = geometrySchlick(NdotV, roughness) * geometrySchlick(NdotL, roughness);
        float3 F = fresnelSchlick(HdotV, F0);
        float3 specular = (D * G) * F / max(4.0 * NdotV * NdotL, 0.001);
        float3 kD = (float3(1.0) - F) * (1.0 - metallic);
        float3 diffuse = kD * base / 3.14159265;
        direct += (diffuse + specular) * Co.rgb * Co.w * atten * NdotL * vis;
    }
    return float4(base * lp.x + direct, albedo.a);
}
