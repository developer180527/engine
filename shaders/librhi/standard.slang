// The standard material on librhi (WO-090): the forward pipeline's shader,
// its shadow and opaque passes. The surface is shaders/surface.slang, which
// bgfx's and wgpu's standard shaders import too, so the three renderers light
// a surface with the same code. Built into the engine with every MESH_*
// defined (engine_slang_metallib_header), as wgpu's is.
//
// No bindings: everything is reached by bindless index (rhi.bindless). The
// pass's root constants name the frame's buffers; the DRAW ID (root word 0,
// rhi_drawId) is the first of a run's entries in the per-draw buffer, and an
// instance's entry is that plus its instance (G4). A draw's entry names its
// mesh (vertex buffer and cooked flags: librhi.mesh pulls the vertices) and
// its material, whose textures are bindless indices too. So one pipeline
// draws every mesh layout, skinned or not: a skinned draw is one whose entry
// has bones and whose mesh carries joints and weights.
//
// Matrices are four float4 COLUMNS in the engine's memory order (bx: the
// translation is floats 12..14), applied as columns.
//
// User words: 0 the frame, 1 the draws, 2 the materials, 3 the bones (4
// float4 columns a matrix), 4 the shadow map (depth, read texel by texel), 5
// the sampler every material texture is read through.

import surface;
import rhi.indirect;
import rhi.bindless;
import librhi.mesh;

// The frame: float4s, read one at a time (a whole-struct load per light
// read 1.3 KB a fragment per light, and cost the pass 40 times wgpu's):
//   0 viewProj (4 columns), 4 camPos, 5 lightParams (x ambient, y count),
//   6 lightViewProj (4 columns), 10 shadowMtx (world -> u, v, depth; 4
//   columns), 14 shadowParams (x enabled, y bias, z texel, w the light's
//   packed index), 15 lights (packLights: 4 a light).
static const uint kViewProj = 0, kCamPos = 4, kLightParams = 5, kLightViewProj = 6, kShadowMtx = 10,
                  kShadowParams = 14, kLights = 15;
float4 frameAt(uint i) { return rhi_buffer<float4>(rhi_userWord(0))[i]; }
void frameMatrix(uint first, out float4 m[4]) { for (uint c = 0; c < 4; ++c) m[c] = frameAt(first + c); }

struct Draw {                    // 96 bytes
    float4 model[4];             // columns
    uint   material;             // index into the materials
    uint   boneBase;             // skinned: its first matrix in the bones
    uint   boneCount;            // skinned: how many; 0 otherwise
    uint   vertexBuffer;         // the mesh's vertices' bindless index
    uint   vertexFlags;          // and its cooked flags (assetlib::VF_*)
    uint   pad0, pad1, pad2;
};

struct MaterialData {            // 64 bytes
    float4 colorFactor;          // u_colorFactor
    float4 params;               // u_params: y roughness, z metallic
    float4 texFlags;             // x has base colour, y has normal map
    uint4  textures;             // x base colour, y normal map: bindless indices
};

Draw drawAt(uint i) { return rhi_buffer<Draw>(rhi_userWord(1))[i]; }
float4 boneColumn(uint i) { return rhi_buffer<float4>(rhi_userWord(3))[i]; }

// The bits librhi.mesh's `has` takes (assetlib::VF_* as bit numbers).
static const uint kNormal = 1, kTangent = 2, kUv0 = 3, kJoints = 6, kWeights = 7;

// This vertex's draw: the run's first entry (the draw ID) plus the instance.
Draw thisDraw(uint instance) { return drawAt(rhi_drawId() + rhi_instanceIndex(instance)); }

bool skinned(Draw d, MeshSource m) { return d.boneCount > 0 && m.has(kJoints) && m.has(kWeights); }

// Linear blend skinning: the weighted sum of the joints' matrices, applied
// as the model is (columns), as wgpu's standard.slang does; the draw's
// boneCount bounds a joint, so a stale mesh reads its own bones only.
void skinMatrix(Draw d, uint4 joints, float4 weights, out float4 m[4]) {
    uint last = max(d.boneCount, 1u) - 1u;
    for (int c = 0; c < 4; ++c) m[c] = float4(0.0);
    for (int k = 0; k < 4; ++k) {
        uint b = (d.boneBase + min(joints[k], last)) * 4u;
        for (int c = 0; c < 4; ++c) m[c] += boneColumn(b + uint(c)) * weights[k];
    }
}

struct VsOut {
    float4 position     : SV_Position;
    float3 worldPos     : TEXCOORD0;
    float3 worldNormal  : TEXCOORD1;
    float4 worldTangent : TEXCOORD2;
    float2 uv           : TEXCOORD3;
    nointerpolation uint material : TEXCOORD4;
};

[shader("vertex")]
VsOut vsMain(uint vertexId : SV_VertexID, uint instance : SV_InstanceID) {
    Draw d = thisDraw(instance);
    MeshSource m = MeshSource(d.vertexBuffer, d.vertexFlags);
    uint v = rhi_vertexIndex(vertexId);
    // What a mesh does not carry reads as wgpu's defaults: normal +Y,
    // tangent +X (right-handed), uv 0.
    float4 position = float4(m.position(v), 1.0);
    float3 normal = m.has(kNormal) ? m.normal(v) : float3(0, 1, 0);
    float4 tangent = m.has(kTangent) ? m.tangent(v) : float4(1, 0, 0, 1);
    float2 uv = m.has(kUv0) ? m.uv0(v) : float2(0, 0);
    if (skinned(d, m)) {
        float4 s[4];
        skinMatrix(d, m.joints(v), m.weights(v), s);
        position = float4(apply(s, position).xyz, 1.0);
        normal = apply(s, float4(normal, 0.0)).xyz;
        tangent = float4(apply(s, float4(tangent.xyz, 0.0)).xyz, tangent.w);
    }
    float4 viewProj[4];
    frameMatrix(kViewProj, viewProj);
    WorldVertex w = toWorld(d.model, viewProj, position, normal, tangent);
    VsOut o;
    o.position = w.position;
    o.worldPos = w.worldPos;
    o.worldNormal = w.worldNormal;
    o.worldTangent = w.worldTangent;
    o.uv = uv;
    o.material = d.material;
    return o;
}

// The shadow pass: the caster's depth from the light, nothing else.
[shader("vertex")]
float4 vsShadow(uint vertexId : SV_VertexID, uint instance : SV_InstanceID) : SV_Position {
    Draw d = thisDraw(instance);
    MeshSource m = MeshSource(d.vertexBuffer, d.vertexFlags);
    uint v = rhi_vertexIndex(vertexId);
    float4 p = float4(m.position(v), 1.0);
    if (skinned(d, m)) {
        float4 s[4];
        skinMatrix(d, m.joints(v), m.weights(v), s);
        p = apply(s, p);
    }
    float4 lightViewProj[4];
    frameMatrix(kLightViewProj, lightViewProj);
    return apply(lightViewProj, apply(d.model, p));
}

[shader("fragment")]
void fsShadow() {}

// The frame's lights and the shadow map, for surface.slang.
struct RhiScene : IScene {
    float4 camPos() { return frameAt(kCamPos); }
    float4 lightParams() { return frameAt(kLightParams); }
    float4 light(int i) { return frameAt(kLights + uint(i)); }
    float4 shadowParams() { return frameAt(kShadowParams); }
    float4 shadowMtx(int c) { return frameAt(kShadowMtx + uint(c)); }
    float shadowDepth(int2 t) { return rhi_resource<Texture2D<float>>(rhi_userWord(4)).Load(int3(t, 0)); }
};

[shader("fragment")]
float4 fsMain(VsOut v) : SV_Target {
    MaterialData d = rhi_buffer<MaterialData>(rhi_userWord(2))[v.material];
    SamplerState s = rhi_sampler(rhi_userWord(5));
    // A fragment's material is its draw's: uniform within a draw, not across
    // a wave that spans two, so the textures are marked non-uniform.
    float4 baseTex = nonuniform(rhi_resource<Texture2D>(d.textures.x)).Sample(s, v.uv);
    float3 normalTex = nonuniform(rhi_resource<Texture2D>(d.textures.y)).Sample(s, v.uv).xyz;
    Material m;
    m.colorFactor = d.colorFactor;
    m.params = d.params;
    m.texFlags = d.texFlags;
    RhiScene scene;
    float4 c = shadeSurface(scene, m, baseTex, normalTex, v.worldPos, v.worldNormal, v.worldTangent);
    if (c.a < 0.01) discard;
    return c;
}
