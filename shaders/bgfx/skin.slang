// Linear blend skinning on bgfx: the bone palette is u_boneMatrices, four
// float4 a bone, each a COLUMN of the bone's matrix (bx's memory order), so
// the blend is applied as surface.slang's apply, as wgpu's is. (vs_skinned.sc
// wrote it v * M with the float4s as rows, in bgfx's HLSL flavour: the same
// product.) 512 float4 is 128 bones, the palette's cap. Read through
// IPalette, so the palette stays where the shader declared it (a parameter
// would copy 8 KB).
static const int kBoneRows = 512;

interface IPalette {
    float4 column(int i);
};

// The blended matrix's four columns, summed in the order the matrices were.
void skinMatrix<P : IPalette>(P palette, float4 indices, float4 weights, out float4 m[4]) {
    int4 idx = int4(indices * 255.0 + 0.5);
    for (int c = 0; c < 4; ++c)
        m[c] = palette.column(idx.x * 4 + c) * weights.x + palette.column(idx.y * 4 + c) * weights.y +
               palette.column(idx.z * 4 + c) * weights.z + palette.column(idx.w * 4 + c) * weights.w;
}
