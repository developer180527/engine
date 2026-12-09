// The standard material on wgpu (WO-146): the opaque pass's shader, ported
// from vs_triangle.sc + fs_triangle.sc (bgfx's standard program) so the two
// renderers light a surface with the same arithmetic. Built into the engine
// (engine_slang_wgsl_header) as bgfx's built-in program is.
//
// Per-draw data is a storage buffer indexed by the instance (G4): a run of
// draws sharing mesh and material is ONE instanced draw whose firstInstance
// is its first entry, so no draw sets a uniform and nothing caps the count.
//
// Matrices are four float4 COLUMNS in the engine's memory order (bx: the
// translation is floats 12..14), applied as columns, so no row/column-major
// convention of any compiler is involved.
//
// The shadow pass draws with vsShadow alone (depth only), from the same
// per-draw buffer, into the map the opaque pass then reads. Its light and
// matrices are world/shadow_setup.h's, as bgfx's are.
//
// Skinned items: vsSkinned and vsShadowSkinned blend their bones, read from
// one storage buffer of matrices (columns) from the draw's boneBase; the
// draw's boneCount bounds a joint, so a stale mesh reads its own bones only.

static const int kMaxLights = 16;

struct Frame {
    float4 viewProj[4];          // columns
    float4 camPos;               // xyz, w = 1
    float4 lightParams;          // x ambient, y light count
    float4 lightViewProj[4];     // the shadow light's view * proj, columns
    float4 shadowMtx[4];         // world -> shadow map (u, v, depth), columns
    float4 shadowParams;         // x enabled, y bias, z texel, w the light's packed index
    float4 lights[kMaxLights * 4];   // packLights: [pos,type][rgb,intensity][dir,range][inner,outer,-,-]
};

struct Draw {
    float4 model[4];             // columns
    uint   material;             // index into materials
    uint   boneBase;             // skinned: its first matrix in bones
    uint   boneCount;            // skinned: how many; 0 otherwise
    uint   pad;
};

struct MaterialData {
    float4 colorFactor;          // u_colorFactor
    float4 params;               // u_params: y roughness, z metallic
    float4 texFlags;             // x has base colour, y has normal map
};

[[vk::binding(0, 0)]] ConstantBuffer<Frame>       frame;
[[vk::binding(1, 0)]] StructuredBuffer<Draw>      draws;
[[vk::binding(2, 0)]] StructuredBuffer<MaterialData> materials;
[[vk::binding(3, 0)]] StructuredBuffer<float4>  bones;   // 4 columns a matrix
// Its own group: the shadow pass renders into this texture, and a pass may
// not also have it bound.
[[vk::binding(0, 2)]] Texture2D<float> shadowMap;   // depth; read texel by texel
[[vk::binding(0, 1)]] Texture2D    baseColor;
[[vk::binding(1, 1)]] Texture2D    normalMap;
[[vk::binding(2, 1)]] SamplerState linearSampler;

struct VsIn {
    float3 position : POSITION;
    float3 normal   : NORMAL;
    float4 tangent  : TANGENT;
    float2 uv       : TEXCOORD0;
};

struct VsSkinIn {
    float3 position : POSITION;
    float3 normal   : NORMAL;
    float4 tangent  : TANGENT;
    float2 uv       : TEXCOORD0;
    uint4  joints   : BLENDINDICES;
    float4 weights  : BLENDWEIGHT;
};

struct VsOut {
    float4 position     : SV_Position;
    float3 worldPos     : TEXCOORD0;
    float3 worldNormal  : TEXCOORD1;
    float4 worldTangent : TEXCOORD2;
    float2 uv           : TEXCOORD3;
    nointerpolation uint material : TEXCOORD4;
};

float4 apply(float4 m[4], float4 v) { return m[0] * v.x + m[1] * v.y + m[2] * v.z + m[3] * v.w; }

VsOut toWorld(Draw d, float3 position, float3 normal, float4 tangent, float2 uv) {
    VsOut o;
    float4 world = apply(d.model, float4(position, 1.0));
    o.worldPos = world.xyz;
    o.position = apply(frame.viewProj, world);
    // Cofactor normal matrix: right under non-uniform scale, no inverse.
    float3 c0 = d.model[0].xyz, c1 = d.model[1].xyz, c2 = d.model[2].xyz;
    float3 n0 = cross(c1, c2), n1 = cross(c2, c0), n2 = cross(c0, c1);
    o.worldNormal = normalize(n0 * normal.x + n1 * normal.y + n2 * normal.z);
    float3 t = normalize(n0 * tangent.x + n1 * tangent.y + n2 * tangent.z);
    o.worldTangent = float4(t, tangent.w);
    o.uv = uv;
    o.material = d.material;
    return o;
}

[shader("vertex")]
VsOut vsMain(VsIn i, uint instance : SV_InstanceID) {
    return toWorld(draws[instance], i.position, i.normal, i.tangent, i.uv);
}

// Linear blend skinning: the weighted sum of the joints' matrices, applied
// as the model is (columns). bgfx's vs_skinned.sc multiplies v * M with the
// palette's floats as rows, which is the same product.
void skinMatrix(Draw d, uint4 joints, float4 weights, out float4 m[4]) {
    uint last = max(d.boneCount, 1u) - 1u;
    for (int c = 0; c < 4; ++c) m[c] = float4(0.0);
    for (int k = 0; k < 4; ++k) {
        uint b = (d.boneBase + min(joints[k], last)) * 4u;
        for (int c = 0; c < 4; ++c) m[c] += bones[b + uint(c)] * weights[k];
    }
}

[shader("vertex")]
VsOut vsSkinned(VsSkinIn i, uint instance : SV_InstanceID) {
    Draw d = draws[instance];
    float4 s[4];
    skinMatrix(d, i.joints, i.weights, s);
    float3 p = apply(s, float4(i.position, 1.0)).xyz;
    float3 n = apply(s, float4(i.normal, 0.0)).xyz;
    float3 t = apply(s, float4(i.tangent.xyz, 0.0)).xyz;
    return toWorld(d, p, n, float4(t, i.tangent.w), i.uv);
}

// The shadow pass: the caster's depth from the light, nothing else.
[shader("vertex")]
float4 vsShadow(float3 position : POSITION, uint instance : SV_InstanceID) : SV_Position {
    return apply(frame.lightViewProj, apply(draws[instance].model, float4(position, 1.0)));
}

[shader("vertex")]
float4 vsShadowSkinned(float3 position : POSITION, uint4 joints : BLENDINDICES, float4 weights : BLENDWEIGHT,
                       uint instance : SV_InstanceID) : SV_Position {
    Draw d = draws[instance];
    float4 s[4];
    skinMatrix(d, joints, weights, s);
    return apply(frame.lightViewProj, apply(d.model, apply(s, float4(position, 1.0))));
}

// bgfx's sampleShadow (fs_triangle.sc): 3 x 3 taps, each the nearest texel
// (bgfx samples with a point sampler, clamped), a slope-scaled bias. Loaded,
// not sampled: no sampler, and no derivative inside the light loop.
float sampleShadow(float3 worldPos, float NdotL) {
    float4 sc = apply(frame.shadowMtx, float4(worldPos, 1.0));
    float3 uv = sc.xyz / sc.w;
    if (uv.x < 0.0 || uv.x > 1.0 || uv.y < 0.0 || uv.y > 1.0 || uv.z > 1.0) return 1.0;
    float bias = max(frame.shadowParams.y * (1.0 - NdotL), frame.shadowParams.y * 0.25);
    float texel = frame.shadowParams.z;
    int size = int(1.0 / texel + 0.5);
    float vis = 0.0;
    for (int x = -1; x <= 1; ++x)
        for (int y = -1; y <= 1; ++y) {
            float2 at = (uv.xy + float2(x, y) * texel) * float(size);
            int2 t = clamp(int2(floor(at)), int2(0), int2(size - 1));
            float d = shadowMap.Load(int3(t, 0));
            vis += (uv.z - bias <= d) ? 1.0 : 0.0;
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

[shader("fragment")]
float4 fsMain(VsOut v) : SV_Target {
    MaterialData m = materials[v.material];
    float roughness = clamp(m.params.y, 0.045, 1.0);
    float metallic = m.params.z;

    float4 baseTex = baseColor.Sample(linearSampler, v.uv);
    float3 normalTex = normalMap.Sample(linearSampler, v.uv).xyz;

    float4 albedo = (m.texFlags.x > 0.5) ? baseTex * m.colorFactor : m.colorFactor;
    if (albedo.a < 0.01) discard;
    float3 base = albedo.rgb;

    float3 Ngeo = normalize(v.worldNormal);
    float3 N = Ngeo;
    if (m.texFlags.y > 0.5) {
        float3 Nts = normalTex * 2.0 - float3(1.0);
        float3 T = normalize(v.worldTangent.xyz);
        T = normalize(T - dot(T, Ngeo) * Ngeo);
        float3 B = cross(Ngeo, T) * v.worldTangent.w;
        N = normalize(T * Nts.x + B * Nts.y + Ngeo * Nts.z);
    }

    float3 V = normalize(frame.camPos.xyz - v.worldPos);
    float NdotV = max(dot(N, V), 0.001);
    float3 F0 = lerp(float3(0.04), base, metallic);

    int count = int(frame.lightParams.y);
    float3 direct = float3(0.0);
    for (int i = 0; i < kMaxLights; ++i) {
        if (i >= count) break;
        float4 P = frame.lights[i * 4 + 0];
        float4 Co = frame.lights[i * 4 + 1];
        float4 Dr = frame.lights[i * 4 + 2];
        float4 Sd = frame.lights[i * 4 + 3];

        float3 L;
        float atten = 1.0;
        if (P.w < 0.5) {
            L = normalize(Dr.xyz);
        } else {
            float3 toL = P.xyz - v.worldPos;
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
        if (frame.shadowParams.x > 0.5 && i == int(frame.shadowParams.w))
            vis = sampleShadow(v.worldPos, NdotL);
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

    return float4(base * frame.lightParams.x + direct, albedo.a);
}
