// The standard program's vertex shader on bgfx for a skinned mesh: the bones
// blend the vertex in the mesh's space (skin.slang), then u_model places it.
import surface;
import varyings;
import skin;

[[vk::binding(0, 0)]] cbuffer UniformBlock : register(b0) {
    float4 u_viewProj[4];
    float4 u_model[4];
    float4 u_boneMatrices[kBoneRows];
};

struct Palette : IPalette {
    float4 column(int i) { return u_boneMatrices[i]; }
};

struct VsIn {
    float3 a_position  : POSITION;
    float3 a_normal    : NORMAL;
    float4 a_tangent   : TANGENT;
    float2 a_texcoord0 : TEXCOORD0;
    float4 a_indices   : BLENDINDICES;
    float4 a_weight    : BLENDWEIGHT;
};

[shader("vertex")]
SurfaceVaryings main(VsIn i) {
    float4 skin[4];
    Palette palette;
    skinMatrix(palette, i.a_indices, i.a_weight, skin);
    float4 p = apply(skin, float4(i.a_position, 1.0));
    float3 n = apply(skin, float4(i.a_normal, 0.0)).xyz;
    float3 t = apply(skin, float4(i.a_tangent.xyz, 0.0)).xyz;
    WorldVertex w = toWorld(u_model, u_viewProj, p, n, float4(t, i.a_tangent.w));
    SurfaceVaryings o;
    o.position = w.position;
    o.v_worldPos = w.worldPos;
    o.v_worldNormal = w.worldNormal;
    o.v_worldTangent = w.worldTangent;
    o.v_texcoord0 = i.a_texcoord0;
    return o;
}
