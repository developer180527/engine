// librhi.mesh — how a librhi vertex shader reads a cooked mesh (WO-090).
// librhi has no vertex buffers: a mesh's vertices are a storage buffer the
// shader pulls from by index. The renderer hands the shader that buffer's
// bindless index (user word 9) and the mesh's vertex flags (word 10, the
// cooked format: assetlib::VF_*, mesh_asset.h). The cooked vertex is
// interleaved in a fixed attribute order, each attribute present by its flag,
// so every offset follows from the flags alone:
//
//   POSITION float3, NORMAL float3, TANGENT float4, TEXCOORD0 float2,
//   TEXCOORD1 float2, COLOR unorm8x4, BLENDINDICES uint8x4, BLENDWEIGHT float4
//
// A .shader lists the attributes it reads ("vertexInputs": ["POSITION",
// "NORMAL"]); the cook defines MESH_<semantic> for each, and only those
// functions exist here. Reading one the .shader does not list is an
// undefined identifier: the cook fails, naming it. The renderer refuses a
// mesh that lacks one the shader lists, by its semantic.
//
//   import librhi.mesh;
//   uint v = rhi_vertexIndex(id);   // never raw SV_VertexID
//   float3 p = meshPosition(v);
//
// A shader drawing many meshes in one pass (the forward pipeline's) names
// each one's buffer and flags itself, from its per-draw data: MeshSource,
// whose readers are the same functions; `has` says whether the mesh carries
// an attribute, for a default where it does not.
module librhi_mesh;

import rhi.indirect;   // rhi_userWord
import rhi.bindless;   // rhi_buffer

// mesh_asset.h's kVertexAttributes sizes, in flag order (VF_POSITION = bit 0).
static const uint kAttributeBytes[8] = { 12, 12, 16, 8, 8, 4, 4, 16 };

// A mesh's vertices: the storage buffer's bindless index and its cooked flags.
public struct MeshSource {
    public uint buffer;
    public uint flags;

    public __init(uint buffer, uint flags) { this.buffer = buffer; this.flags = flags; }

    // Whether the mesh carries attribute `bit` (VF_POSITION = bit 0).
    public bool has(uint bit) { return (flags & (1u << bit)) != 0; }

    // Where attribute `bit` starts in a vertex, and a vertex's size: the
    // sizes of the attributes the mesh carries, in order.
    uint offset(uint bit) {
        uint off = 0;
        for (uint b = 0; b < bit; ++b)
            if ((flags & (1u << b)) != 0) off += kAttributeBytes[b];
        return off;
    }
    uint stride() { return offset(8); }
    uint word(uint v, uint bit, uint w) { return rhi_buffer<uint>(buffer)[(v * stride() + offset(bit)) / 4 + w]; }
    float f(uint v, uint bit, uint w) { return asfloat(word(v, bit, w)); }

#ifdef MESH_POSITION
    public float3 position(uint v) { return float3(f(v, 0, 0), f(v, 0, 1), f(v, 0, 2)); }
#endif
#ifdef MESH_NORMAL
    public float3 normal(uint v) { return float3(f(v, 1, 0), f(v, 1, 1), f(v, 1, 2)); }
#endif
#ifdef MESH_TANGENT
    public float4 tangent(uint v) { return float4(f(v, 2, 0), f(v, 2, 1), f(v, 2, 2), f(v, 2, 3)); }
#endif
#ifdef MESH_TEXCOORD0
    public float2 uv0(uint v) { return float2(f(v, 3, 0), f(v, 3, 1)); }
#endif
#ifdef MESH_TEXCOORD1
    public float2 uv1(uint v) { return float2(f(v, 4, 0), f(v, 4, 1)); }
#endif
#ifdef MESH_COLOR
    public float4 color(uint v) { return unpackUnorm4x8ToFloat(word(v, 5, 0)); }
#endif
#ifdef MESH_BLENDINDICES
    public uint4 joints(uint v) { return unpackUint4x8ToUint32(word(v, 6, 0)); }
#endif
#ifdef MESH_BLENDWEIGHT
    public float4 weights(uint v) { return float4(f(v, 7, 0), f(v, 7, 1), f(v, 7, 2), f(v, 7, 3)); }
#endif
};

// The mesh the renderer set for a shader drawing one (user words 9 and 10).
public MeshSource meshSource() { return MeshSource(rhi_userWord(9), rhi_userWord(10)); }

#ifdef MESH_POSITION
public float3 meshPosition(uint v) { return meshSource().position(v); }
#endif
#ifdef MESH_NORMAL
public float3 meshNormal(uint v) { return meshSource().normal(v); }
#endif
#ifdef MESH_TANGENT
public float4 meshTangent(uint v) { return meshSource().tangent(v); }
#endif
#ifdef MESH_TEXCOORD0
public float2 meshUv0(uint v) { return meshSource().uv0(v); }
#endif
#ifdef MESH_TEXCOORD1
public float2 meshUv1(uint v) { return meshSource().uv1(v); }
#endif
#ifdef MESH_COLOR
public float4 meshColor(uint v) { return meshSource().color(v); }
#endif
#ifdef MESH_BLENDINDICES
public uint4 meshJoints(uint v) { return meshSource().joints(v); }
#endif
#ifdef MESH_BLENDWEIGHT
public float4 meshWeights(uint v) { return meshSource().weights(v); }
#endif
