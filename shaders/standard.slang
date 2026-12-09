// The standard material on wgpu (WO-146): the opaque pass's shader. The
// surface itself is shaders/surface.slang, which bgfx's standard program
// (shaders/bgfx/) imports too, so the two renderers light a surface with the
// same code (WO-147). Built into the engine (engine_slang_wgsl_header) as
// bgfx's built-in program is.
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

import surface;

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

VsOut toVaryings(Draw d, float3 position, float3 normal, float4 tangent, float2 uv) {
    WorldVertex w = toWorld(d.model, frame.viewProj, float4(position, 1.0), normal, tangent);
    VsOut o;
    o.position = w.position;
    o.worldPos = w.worldPos;
    o.worldNormal = w.worldNormal;
    o.worldTangent = w.worldTangent;
    o.uv = uv;
    o.material = d.material;
    return o;
}

[shader("vertex")]
VsOut vsMain(VsIn i, uint instance : SV_InstanceID) {
    return toVaryings(draws[instance], i.position, i.normal, i.tangent, i.uv);
}

// Linear blend skinning: the weighted sum of the joints' matrices, applied
// as the model is (columns), as bgfx's skin.slang does.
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
    return toVaryings(d, p, n, float4(t, i.tangent.w), i.uv);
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

// The frame's lights and the shadow map, for surface.slang.
struct WgpuScene : IScene {
    float4 camPos() { return frame.camPos; }
    float4 lightParams() { return frame.lightParams; }
    float4 light(int i) { return frame.lights[i]; }
    float4 shadowParams() { return frame.shadowParams; }
    float4 shadowMtx(int c) { return frame.shadowMtx[c]; }
    float shadowDepth(int2 t) { return shadowMap.Load(int3(t, 0)); }
};

[shader("fragment")]
float4 fsMain(VsOut v) : SV_Target {
    MaterialData d = materials[v.material];
    float4 baseTex = baseColor.Sample(linearSampler, v.uv);
    float3 normalTex = normalMap.Sample(linearSampler, v.uv).xyz;
    Material m;
    m.colorFactor = d.colorFactor;
    m.params = d.params;
    m.texFlags = d.texFlags;
    WgpuScene scene;
    float4 c = shadeSurface(scene, m, baseTex, normalTex, v.worldPos, v.worldNormal, v.worldTangent);
    if (c.a < 0.01) discard;
    return c;
}
