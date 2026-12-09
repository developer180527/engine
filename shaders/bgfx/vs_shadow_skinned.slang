// The shadow pass on bgfx for a skinned caster (skin.slang).
import surface;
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
    float3 a_position : POSITION;
    float4 a_indices  : BLENDINDICES;
    float4 a_weight   : BLENDWEIGHT;
};

[shader("vertex")]
float4 main(VsIn i) : SV_Position {
    float4 skin[4];
    Palette palette;
    skinMatrix(palette, i.a_indices, i.a_weight, skin);
    return apply(u_viewProj, apply(u_model, apply(skin, float4(i.a_position, 1.0))));
}
