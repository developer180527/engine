// ── mesh_backend_test — ImportedScene -> cooked mesh (WO-011) ──────────────────
//
// The one cook back end, tested through ImportedScene values only. No file is
// parsed, as WO-011 requires: the back end is built against the contract, not
// against a parser. Every case cooks to a temp directory and reads the result
// back with assetlib::loadMesh, so what is checked is the cooked BYTES the
// runtime will load, not an in-memory intermediate.
//
// Scenes come from the contract suite's references (import_contract.h) where
// one fits, so the back end and every front end are judged against the same
// meaning.
#include <array>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

#include <assetlib/mesh_asset.h>
#include <ozz/animation/runtime/animation.h>
#include <ozz/animation/runtime/sampling_job.h>
#include <ozz/animation/runtime/skeleton.h>
#include <ozz/base/io/archive.h>
#include <ozz/base/io/stream.h>
#include <ozz/base/maths/soa_transform.h>
#include <ozz/base/span.h>

#include "assets/cookers/mesh/mesh_backend.h"
#include "core/bone_limit.h"   // kMaxSkeletonBones, kMaxDrawBones
#include "import_contract.h"

static int g_failures = 0;
#define CHECK(c, ...) do { if (!(c)) { std::printf("  FAIL  " __VA_ARGS__); std::printf("\n"); ++g_failures; } \
                           else { std::printf("  ok    " __VA_ARGS__); std::printf("\n"); } } while (0)

namespace fs = std::filesystem;
using namespace imp;
using impcontract::Case;

static fs::path g_dir;

struct Cooked {
    assetlib::CookResult result;
    meshcook::BackendReport report;
    assetlib::MeshAsset asset;
    bool loaded = false;
    fs::path path;
};
static Cooked cook(const ImportedScene& s, const std::string& name) {
    Cooked c;
    assetlib::CookContext ctx;
    ctx.sourcePath = g_dir / "src" / (name + ".fake");
    ctx.outputPath = g_dir / "out" / (name + ".cooked");
    fs::remove(ctx.outputPath);
    c.path = ctx.outputPath;
    c.result = meshcook::cookImportedScene(s, ctx, &c.report);
    if (c.result.success) c.loaded = assetlib::loadMesh(c.asset, ctx.outputPath);
    return c;
}

struct V48 { float px, py, pz, nx, ny, nz, tx, ty, tz, tw, u, v; };
struct V68 { float px, py, pz, nx, ny, nz, tx, ty, tz, tw, u, v; uint8_t j[4]; float w[4]; };
static V48 vtx(const assetlib::MeshAsset& a, uint32_t i) { V48 v; std::memcpy(&v, a.vertexData.data() + i * 48, 48); return v; }
static V68 skv(const assetlib::MeshAsset& a, uint32_t i) { V68 v; std::memcpy(&v, a.vertexData.data() + i * 68, 68); return v; }
static uint32_t idx(const assetlib::MeshAsset& a, uint32_t i) {
    if (a.header.indexStride == 2) { uint16_t x; std::memcpy(&x, a.indexData.data() + i * 2, 2); return x; }
    uint32_t x; std::memcpy(&x, a.indexData.data() + i * 4, 4); return x;
}
static bool near(float a, float b, float e = 1e-4f) { return std::fabs(a - b) <= e; }
static bool near3(float x, float y, float z, float ex, float ey, float ez) { return near(x, ex) && near(y, ey) && near(z, ez); }
static bool hasNote(const Cooked& c, const std::string& needle) {
    for (const auto& n : c.report.notes) if (n.find(needle) != std::string::npos) return true;
    return false;
}

// The triangle's winding agrees with its vertex normal: the front face faces
// where the normal points. This is what a mirrored instance breaks.
static bool windingMatchesNormal(const assetlib::MeshAsset& a, uint32_t tri) {
    const V48 p = vtx(a, idx(a, tri * 3)), q = vtx(a, idx(a, tri * 3 + 1)), r = vtx(a, idx(a, tri * 3 + 2));
    const float e1[3] = {q.px - p.px, q.py - p.py, q.pz - p.pz}, e2[3] = {r.px - p.px, r.py - p.py, r.pz - p.pz};
    const float n[3] = {e1[1] * e2[2] - e1[2] * e2[1], e1[2] * e2[0] - e1[0] * e2[2], e1[0] * e2[1] - e1[1] * e2[0]};
    return n[0] * p.nx + n[1] * p.ny + n[2] * p.nz > 0;
}

// A 4x4 uncompressed TGA (one full BC block) — stb_image here is built with PNG,
// JPEG and TGA only.
static std::vector<uint8_t> tga(uint8_t r, uint8_t g, uint8_t b) {
    std::vector<uint8_t> t(18, 0);
    t[2] = 2; t[12] = 4; t[14] = 4; t[16] = 32; t[17] = 8;   // truecolour, 4x4, 32 bpp
    for (int i = 0; i < 16; ++i) { t.push_back(b); t.push_back(g); t.push_back(r); t.push_back(255); }
    return t;
}

int main() {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    std::printf("mesh_backend_test\n");
    g_dir = fs::temp_directory_path() / "wo011_mesh_backend";
    fs::remove_all(g_dir);
    fs::create_directories(g_dir / "src");
    fs::create_directories(g_dir / "out");

    // ── 1. Refusals: nothing written, and a reason that names the problem ────
    std::printf("1. refusals\n");
    {
        ImportedScene bad = impcontract::expected(Case::UnitTriangle);
        bad.meshes[0].indices[2] = 9;
        Cooked c = cook(bad, "invalid");
        CHECK(!c.result.success && c.result.error.find("indices") != std::string::npos && !fs::exists(c.path),
              "an invalid scene is refused, naming the check: %s", c.result.error.c_str());

        ImportedScene wrong = impcontract::expected(Case::UnitTriangle);
        wrong.dropped = {{Dropped::Kind::Skin, Dropped::Effect::Wrong, 1, "1 skin on 'Body'"}};
        c = cook(wrong, "wrong");
        CHECK(!c.result.success && c.result.error.find("skin: 1 skin on 'Body'") != std::string::npos && !fs::exists(c.path),
              "a Wrong loss is refused, naming it: %s", c.result.error.c_str());

        ImportedScene clipsOnly = impcontract::expected(Case::SkinnedColumn);
        clipsOnly.meshes.clear(); clipsOnly.nodes[0].meshes.clear(); clipsOnly.materials.clear();
        c = cook(clipsOnly, "clips_only");
        CHECK(!c.result.success && c.result.skipped && !fs::exists(c.path),
              "a scene with clips and no triangles is skipped for the clip cooker: %s", c.result.error.c_str());

        // A skeleton past 256 bones, more than an 8-bit joint can name, cooks:
        // the joints index each submesh's bone map, not the skeleton (WO-053).
        ImportedScene many = impcontract::expected(Case::SkinnedColumn);
        for (int i = 2; i < 300; ++i) {
            Bone b; b.name = "B" + std::to_string(i); b.parent = 0;
            many.skeleton->bones.push_back(b);
        }
        c = cook(many, "many_bones");
        CHECK(c.loaded && c.asset.header.boneCount == 300 && !c.asset.boneMap.empty() && c.asset.boneMap.size() <= 2,
              "a 300-bone skeleton cooks, its mesh's map naming only the bones it weights (%zu entries; %s)",
              c.loaded ? c.asset.boneMap.size() : (size_t)0, c.result.error.c_str());

        // The limit is the RUNTIME's: ozz animates at most kMaxSkeletonBones
        // (1 024). Under WO-040 it was the GPU palette's 128, and before that
        // the back end allowed 256 while the runtime skinned 128, so a rig in
        // between drew in bind pose, never animated, with no message. At the
        // limit it cooks; one over, it is refused with the count and the limit.
        c = cook(impcontract::build::rig(kMaxSkeletonBones), "rig_at_limit");
        CHECK(c.loaded && c.asset.header.boneCount == (uint32_t)kMaxSkeletonBones,
              "a rig of exactly %d bones cooks (%u bones; %s)", kMaxSkeletonBones,
              c.loaded ? c.asset.header.boneCount : 0u, c.result.error.c_str());
        c = cook(impcontract::build::rig(kMaxSkeletonBones + 1), "rig_over_limit");
        CHECK(!c.result.success && c.result.error.find(std::to_string(kMaxSkeletonBones + 1) + " bones") != std::string::npos &&
              c.result.error.find("at most " + std::to_string(kMaxSkeletonBones)) != std::string::npos,
              "a rig of %d bones is refused, naming the count and the limit: %s", kMaxSkeletonBones + 1, c.result.error.c_str());
    }

    // ── 2. A static mesh, field by field ────────────────────────────────────
    std::printf("2. static: the unit triangle\n");
    {
        Cooked c = cook(impcontract::expected(Case::UnitTriangle), "tri");
        const auto& a = c.asset;
        CHECK(c.result.success && c.loaded, "cooks and loads back (%s)", c.result.error.c_str());
        CHECK(a.header.version == 2 && a.header.vertexStride == 48 && a.header.boneCount == 0
              && a.header.vertexCount == 3 && a.header.indexCount == 3 && a.header.indexStride == 2,
              "static layout: v2, 48-byte vertices, 16-bit indices");
        CHECK(idx(a, 0) == 0 && idx(a, 1) == 1 && idx(a, 2) == 2, "winding kept");
        const V48 v1 = vtx(a, 1);
        CHECK(near3(v1.px, v1.py, v1.pz, 1, 0, 0) && near3(v1.nx, v1.ny, v1.nz, 0, 0, 1) && near(v1.u, 1) && near(v1.v, 1),
              "position, normal and UV of vertex 1");
        // No tangents in the source: generated. u grows along +X; v grows along
        // -Y (top-left UV origin), so cross(N, T) = +Y points AGAINST dP/dv: w = -1.
        CHECK(near3(v1.tx, v1.ty, v1.tz, 1, 0, 0) && v1.tw == -1.0f,
              "a missing tangent is generated: (%g %g %g, w %g), want (1 0 0, w -1)", v1.tx, v1.ty, v1.tz, v1.tw);
        CHECK(near3(a.header.boundsMin[0], a.header.boundsMin[1], a.header.boundsMin[2], 0, 0, 0) &&
              near3(a.header.boundsMax[0], a.header.boundsMax[1], a.header.boundsMax[2], 1, 1, 0), "bounds");
        CHECK(a.materials.size() == 1 && near(a.materials[0].roughness, 0.7f) && a.materials[0].flags == 0,
              "one material, default roughness, no textures");
        CHECK(windingMatchesNormal(a, 0), "the front face faces along the normal");

        ImportedScene withT = impcontract::expected(Case::UnitTriangle);
        withT.meshes[0].tangents.assign(3, {0, 1, 0, 1});
        const V48 t = vtx(cook(withT, "tri_tangents").asset, 0);
        CHECK(near3(t.tx, t.ty, t.tz, 0, 1, 0) && t.tw == 1.0f, "a source tangent is kept, handedness included");
    }

    // ── 3. Node transforms are baked; a mirrored instance is not inside-out ─
    std::printf("3. baking\n");
    {
        Cooked c = cook(impcontract::expected(Case::NodeTransforms), "nodes");
        const auto& a = c.asset;
        CHECK(c.loaded && a.header.vertexCount == 6 && a.header.submeshCount == 2,
              "one mesh on two nodes cooks as two instances");
        const V48 r = vtx(a, 1);                          // Raised: (1,0,0) + (0,2,0)
        CHECK(near3(r.px, r.py, r.pz, 1, 2, 0), "the first instance is translated");
        const V48 t = vtx(a, 4);                          // Turned: rotY90 maps +X -> -Z, then raised
        CHECK(near3(t.px, t.py, t.pz, 0, 2, -1) && near3(t.nx, t.ny, t.nz, 1, 0, 0) && near3(t.tx, t.ty, t.tz, 0, 0, -1),
              "the second is rotated: position, normal (+Z -> +X) and tangent (+X -> -Z)");
        CHECK(idx(a, 3) == 3 && windingMatchesNormal(a, 0) && windingMatchesNormal(a, 1),
              "indices rebased per instance; both face the right way");

        ImportedScene mirror = impcontract::expected(Case::UnitTriangle);
        mirror.nodes[0].local.m[0] = -1;                  // scale x by -1: a mirrored instance
        Cooked m = cook(mirror, "mirror");
        const V48 mv = vtx(m.asset, 1);
        CHECK(near3(mv.px, mv.py, mv.pz, -1, 0, 0), "a mirrored instance's positions are mirrored");
        CHECK(idx(m.asset, 1) == 2 && idx(m.asset, 2) == 1, "its winding is flipped back ...");
        CHECK(windingMatchesNormal(m.asset, 0), "... so its front face still faces along its normal (not inside-out)");
        CHECK(mv.tw == 1.0f && near3(mv.tx, mv.ty, mv.tz, -1, 0, 0), "and its tangent handedness flips with it");
    }

    // ── 4. Submeshes and materials ──────────────────────────────────────────
    std::printf("4. submeshes and materials\n");
    {
        Cooked c = cook(impcontract::expected(Case::TwoMaterialQuad), "quad");
        const auto& a = c.asset;
        CHECK(a.submeshes.size() == 2 && a.submeshes[0].indexOffset == 0 && a.submeshes[0].indexCount == 3 &&
              a.submeshes[1].indexOffset == 3 && a.submeshes[1].materialIndex == 1, "two submeshes, in order, own materials");
        CHECK(a.materials.size() == 2 && near(a.materials[0].baseColorFactor[0], 1) && near(a.materials[1].baseColorFactor[2], 1),
              "two materials, red then blue");

        ImportedScene big = impcontract::expected(Case::UnitTriangle);
        Mesh& m = big.meshes[0];
        m.positions.resize(66000, {0, 0, 0}); m.normals.resize(66000, {0, 0, 1}); m.uv0.resize(66000, {0, 0});
        m.indices = {0, 1, 2, 65999, 1, 2};
        m.submeshes = {{0, 6, 0}};
        m.positions[65999] = {0, 0, 1};
        Cooked b = cook(big, "big");
        CHECK(b.loaded && b.asset.header.indexStride == 4 && idx(b.asset, 3) == 65999,
              "more than 65535 vertices switches to 32-bit indices");
    }

    // ── 5. Textures: one rule, every texture a deduplicated sibling ─────────
    std::printf("5. textures\n");
    {
        ImportedScene s = impcontract::expected(Case::TwoMaterialQuad);
        s.materials[0].baseColor = {.embedded = tga(255, 0, 0), .embeddedName = "red"};
        s.materials[1].baseColor = {.embedded = tga(255, 0, 0), .embeddedName = "red again"};      // identical bytes
        { std::ofstream f(g_dir / "src" / "blue.tga", std::ios::binary); const auto b = tga(0, 0, 255); f.write((const char*)b.data(), (std::streamsize)b.size()); }
        s.materials[1].normal = {.path = "blue.tga"};                        // external, relative to the source
        s.materials[0].normal = {.path = "missing.tga"};
        Cooked c = cook(s, "textured");
        const auto& a = c.asset;
        CHECK(c.loaded && (a.materials[0].flags & assetlib::kMatFlag_HasBaseColor) &&
              std::string(a.materials[0].baseColorPath) == std::string(a.materials[1].baseColorPath),
              "two materials with identical embedded bytes share one sibling (%s)", a.materials[0].baseColorPath);
        CHECK(fs::exists(g_dir / "out" / a.materials[0].baseColorPath), "the embedded texture is written beside the mesh");
        CHECK((a.materials[1].flags & assetlib::kMatFlag_HasNormalMap) && fs::exists(g_dir / "out" / a.materials[1].normalMapPath),
              "an external texture, relative to the source file, is cooked to a sibling too (%s)", a.materials[1].normalMapPath);
        CHECK(!(a.materials[0].flags & assetlib::kMatFlag_HasNormalMap) && hasNote(c, "'missing.tga' could not be read"),
              "an unreadable texture leaves its slot empty and says so");
    }

    // ── 6. Skinned: skeleton, weights, clips ────────────────────────────────
    std::printf("6. skinned\n");
    {
        Cooked c = cook(impcontract::expected(Case::SkinnedColumn), "column");
        const auto& a = c.asset;
        CHECK(c.loaded && a.header.version == 7 && a.header.vertexStride == 68 && a.header.boneCount == 2,
              "skinned layout: v7, 68-byte vertices, 2 bones (%s)", c.result.error.c_str());
        // Its one submesh weights both bones, so a map would send as much as the
        // whole palette: no map, the joints index the skeleton (a tie goes to
        // no map; WO-053).
        CHECK(c.loaded && a.submeshes.size() == 1 && a.submeshes[0].boneMapCount == 0 && a.boneMap.empty() &&
              hasNote(c, "no bone maps"), "no bone map: one section weighting the whole 2-bone palette");
        const V68 mid = skv(a, 2);
        CHECK(near3(mid.px, mid.py, mid.pz, -0.1f, 0.5f, 0) && mid.j[0] == 0 && mid.j[1] == 1 &&
              near(mid.w[0], 0.5f) && near(mid.w[1], 0.5f), "mesh-space position and blended weights");
        CHECK(a.bones.size() == 2 && std::string(a.bones[1].name) == "Spine" && a.bones[1].parentIndex == 0 &&
              near(a.bones[1].localBindMatrix[13], 0.5f) && near(a.bones[1].inverseBindMatrix[13], -0.5f),
              "bones: names, parents, bind and inverse-bind matrices");
        CHECK(!a.skeletonBlob.empty() && a.clips.size() == 1 && a.clips[0].name == "Bend" &&
              a.clips[0].mappedTracks == 1 && a.clips[0].totalTracks == 1, "skeleton archive and one clip, 'Bend'");

        // Read the clip back and SAMPLE it: at the end, Spine is turned 45° about Z.
        // This is what proves the keys were not conjugated on the way in.
        ozz::animation::Skeleton skel; ozz::animation::Animation anim;
        { ozz::io::MemoryStream ms; ms.Write(a.skeletonBlob.data(), a.skeletonBlob.size()); ms.Seek(0, ozz::io::Stream::kSet);
          ozz::io::IArchive ar(&ms); ar >> skel; }
        { ozz::io::MemoryStream ms; ms.Write(a.clips[0].blob.data(), a.clips[0].blob.size()); ms.Seek(0, ozz::io::Stream::kSet);
          ozz::io::IArchive ar(&ms); ar >> anim; }
        ozz::animation::SamplingJob::Context sctx; sctx.Resize(skel.num_joints());
        std::vector<ozz::math::SoaTransform> locals((size_t)skel.num_soa_joints());
        ozz::animation::SamplingJob job;
        job.animation = &anim; job.context = &sctx; job.ratio = 1.0f; job.output = ozz::make_span(locals);
        int spine = -1;
        for (int j = 0; j < skel.num_joints(); ++j) if (std::string(skel.joint_names()[j]) == "Spine") spine = j;
        const bool ran = job.Run() && spine >= 0;
        float qz[4] = {}, qw[4] = {};
        if (ran) {
            ozz::math::StorePtrU(locals[(size_t)spine / 4].rotation.z, qz);
            ozz::math::StorePtrU(locals[(size_t)spine / 4].rotation.w, qw);
        }
        CHECK(ran && near(anim.duration(), 1.0f) && near(std::fabs(qz[spine % 4]), 0.38268343f, 1e-3f) &&
              near(std::fabs(qw[spine % 4]), 0.92387953f, 1e-3f) && qz[spine % 4] * qw[spine % 4] > 0,
              "the clip samples to Spine at +45° about Z at its end (z %.4f, w %.4f)", ran ? qz[spine % 4] : 0.f, ran ? qw[spine % 4] : 0.f);

        // A rotated bind bone: stored as the source turns it (BUG-0255; it was
        // stored conjugated, for a renderer that drew rotations mirrored).
        ImportedScene rot = impcontract::expected(Case::SkinnedColumn);
        Float4x4& L = rot.skeleton->bones[1].bindLocal;   // 90° about Z, then (0, 0.5, 0)
        L.m[0] = 0; L.m[1] = 1; L.m[4] = -1; L.m[5] = 0;
        Float4x4& I = rot.skeleton->bones[1].inverseBind; // inverse of T(0,0.5,0)·Rz(90) = Rz(-90)·T(0,-0.5,0)
        I = {}; I.m[0] = 0; I.m[1] = -1; I.m[4] = 1; I.m[5] = 0; I.m[12] = -0.5f; I.m[13] = 0;
        Cooked rc = cook(rot, "rotated_bone");
        CHECK(rc.loaded && near(rc.asset.bones[1].bindRotation[2], 0.70710678f, 1e-4f) &&
              near(rc.asset.bones[1].bindRotation[3], 0.70710678f, 1e-4f),
              "a bone turned +90° about Z is stored as +90° about Z (z %.4f, w %.4f) (%s)",
              rc.loaded ? rc.asset.bones[1].bindRotation[2] : 0.f, rc.loaded ? rc.asset.bones[1].bindRotation[3] : 0.f,
              rc.result.error.c_str());
    }

    // ── 6b. Bone maps (WO-053) ──────────────────────────────────────────────
    // A 40-bone rig, one mesh, two submeshes sharing two vertices:
    //   v0 bones 0 and 5 (half each)   v1 bone 5   v2 bone 3 (and bone 7 at
    //   weight 0)                      v3 bone 20
    //   submesh 0 = (0, 1, 3): bones {0, 5, 20}
    //   submesh 1 = (0, 3, 2): bones {0, 3, 5, 20}
    // Bone 3 shifts 5 and 20 along in the second map, so a shared vertex not
    // copied reads the wrong bones in one submesh or the other.
    std::printf("6b. bone maps\n");
    {
        ImportedScene s = impcontract::build::rig(40);
        Mesh& m = s.meshes[0];
        m.joints  = {{0, 5, 0, 0}, {5, 0, 0, 0}, {3, 7, 0, 0}, {20, 0, 0, 0}};
        m.weights = {{0.5f, 0.5f, 0, 0}, {1, 0, 0, 0}, {1, 0, 0, 0}, {1, 0, 0, 0}};
        m.indices = {0, 1, 3, 0, 3, 2};
        m.submeshes = {{0, 3, 0}, {3, 3, 1}};
        s.materials.push_back(impcontract::build::material("Cloth", {1, 0, 0, 1}));
        Cooked c = cook(s, "bone_maps");
        const auto& a = c.asset;
        auto mapOf = [&](size_t si) {
            const auto& sm = a.submeshes[si];
            return std::vector<uint16_t>(a.boneMap.begin() + sm.boneMapOffset,
                                         a.boneMap.begin() + sm.boneMapOffset + sm.boneMapCount);
        };
        const bool ok = c.loaded && a.submeshes.size() == 2;
        CHECK(ok && mapOf(0) == std::vector<uint16_t>({0, 5, 20}) && mapOf(1) == std::vector<uint16_t>({0, 3, 5, 20}),
              "each submesh's map is the bones its vertices weight, sorted; a weight-0 joint is not one (%s)",
              c.result.error.c_str());
        CHECK(ok && a.header.vertexCount == 6, "the two vertices both submeshes use are copied for the second (%u vertices)",
              ok ? a.header.vertexCount : 0u);
        // Every corner, through its submesh's map, weights the bones the
        // source vertex did, by the same amounts: maps change no skinning.
        const std::array<uint16_t, 4> want[4] = {{0, 5, 0, 0}, {5, 0, 0, 0}, {3, 0, 0, 0}, {20, 0, 0, 0}};
        int wrong = 0, zeroed = 0;
        for (size_t si = 0; ok && si < 2; ++si) {
            const auto map = mapOf(si);
            for (uint32_t i = a.submeshes[si].indexOffset; i < a.submeshes[si].indexOffset + a.submeshes[si].indexCount; ++i) {
                const V68 v = skv(a, idx(a, i));
                const uint32_t src = m.indices[i];
                for (int k = 0; k < 4; ++k) {
                    if (v.w[k] == 0.0f) { zeroed += v.j[k] == 0; continue; }
                    wrong += v.j[k] >= map.size() || map[v.j[k]] != want[src][k] || !near(v.w[k], k == 0 ? m.weights[src].x : m.weights[src].y);
                }
            }
        }
        CHECK(ok && wrong == 0 && zeroed > 0, "every corner weights its source vertex's bones through its map (%d wrong); "
              "a weight-0 joint is written 0", wrong);

        // Two submeshes weighting the same bones share one map and one set of vertices.
        ImportedScene same = impcontract::build::rig(40);
        same.meshes[0].submeshes = {{0, 3, 0}, {3, 3, 0}};
        Cooked sc = cook(same, "bone_maps_shared");
        CHECK(sc.loaded && sc.asset.submeshes.size() == 2 &&
              sc.asset.submeshes[0].boneMapOffset == sc.asset.submeshes[1].boneMapOffset &&
              sc.asset.boneMap.size() == 2 && sc.asset.header.vertexCount == 4,
              "identical maps share one run of the table, and no vertex is copied (%zu entries, %u vertices)",
              sc.loaded ? sc.asset.boneMap.size() : (size_t)0, sc.loaded ? sc.asset.header.vertexCount : 0u);
    }

    // ── 6c. Splitting a submesh past 128 bones (WO-053) ─────────────────────
    // A strip on an N-bone rig: vertex i weighted 0.75 to bone i and 0.25 to
    // bone (i + 1) % N, triangle t = (t, t+1, t+2). Triangle t weights bones
    // t .. t+3, so one submesh weights all N, and the greedy split cuts it
    // where the next triangle would bring a group past 128. Consecutive groups
    // share the vertices at their seam, whose joints must then index two
    // different maps: they are copied.
    std::printf("6c. splitting\n");
    {
        auto strip = [](int bones) {
            ImportedScene s = impcontract::build::rig(bones);
            Mesh& m = s.meshes[0];
            const int verts = bones;
            m.positions.clear(); m.normals.clear(); m.uv0.clear(); m.joints.clear(); m.weights.clear(); m.indices.clear();
            for (int i = 0; i < verts; ++i) {
                m.positions.push_back({(float)i * 0.01f, (float)(i % 2) * 0.01f, 0});
                m.normals.push_back({0, 0, 1});
                m.uv0.push_back({0, 0});
                m.joints.push_back({(uint16_t)i, (uint16_t)((i + 1) % bones), 0, 0});
                m.weights.push_back({0.75f, 0.25f, 0, 0});
            }
            for (int t = 0; t + 2 < verts; ++t) {
                // Alternate the winding so every triangle faces +Z.
                if (t % 2 == 0) m.indices.insert(m.indices.end(), {(uint32_t)t, (uint32_t)t + 1, (uint32_t)t + 2});
                else            m.indices.insert(m.indices.end(), {(uint32_t)t + 1, (uint32_t)t, (uint32_t)t + 2});
            }
            m.submeshes = {{0, (uint32_t)m.indices.size(), 0}};
            return s;
        };
        // Every corner of every cooked submesh, through that submesh's map,
        // weights the bones its source vertex did, by the same amounts, and
        // sits where it did: splitting changes no triangle's skinning. Index
        // positions are kept by the split (groups are runs of the original
        // indices), so cooked index i is source index i.
        auto checkSkinning = [](const Cooked& c, const Mesh& m, int& wrong, int& overfull) {
            const auto& a = c.asset;
            wrong = 0; overfull = 0;
            uint32_t covered = 0;
            for (const auto& sm : a.submeshes) {
                overfull += sm.boneMapCount == 0 || sm.boneMapCount > (uint16_t)kMaxDrawBones;
                covered += sm.indexCount;
                for (uint32_t i = sm.indexOffset; i < sm.indexOffset + sm.indexCount; ++i) {
                    const V68 v = skv(a, idx(a, i));
                    const uint32_t src = m.indices[i];
                    wrong += !near3(v.px, v.py, v.pz, m.positions[src].x, m.positions[src].y, m.positions[src].z);
                    const float sw[2] = {m.weights[src].x, m.weights[src].y};
                    for (int k = 0; k < 2; ++k) {
                        const bool inMap = v.j[k] < sm.boneMapCount;
                        wrong += !inMap || a.boneMap[sm.boneMapOffset + v.j[k]] != m.joints[src][k] || !near(v.w[k], sw[k]);
                    }
                }
            }
            wrong += covered != (uint32_t)m.indices.size();
        };

        // 129 bones: exactly two groups. Triangles 0 .. 124 weight bones
        // 0 .. 127; triangle 125 would add bone 128, the 129th, so the second
        // group starts there (triangles 125 and 126; the last vertex's second
        // bone wraps to 0).
        ImportedScene s129 = strip(129);
        Cooked c = cook(s129, "split_129");
        int wrong = 0, overfull = 0;
        if (c.loaded) checkSkinning(c, s129.meshes[0], wrong, overfull);
        CHECK(c.loaded && c.asset.submeshes.size() == 2, "a submesh weighting 129 bones splits into exactly two (%zu; %s)",
              c.loaded ? c.asset.submeshes.size() : (size_t)0, c.result.error.c_str());
        CHECK(c.loaded && overfull == 0 && c.asset.submeshes[0].materialIndex == 0 &&
              c.asset.submeshes[1].materialIndex == 0 &&
              c.asset.submeshes[1].indexOffset == c.asset.submeshes[0].indexOffset + c.asset.submeshes[0].indexCount,
              "each half has a map of 1 .. 128, the material it came from, and the next run of indices");
        CHECK(c.loaded && wrong == 0, "splitting changes no corner's position, bones or weights (%d wrong)", wrong);
        CHECK(c.loaded && c.asset.header.vertexCount > 129 && hasNote(c, "split"),
              "the seam's vertices are copied (%u vertices from 129), and the cook says it split",
              c.loaded ? c.asset.header.vertexCount : 0u);

        // 1 024 bones, the most a skeleton may have: group n starts at
        // triangle 125(n - 1) and holds 125 triangles (128 bones), so it takes
        // 9 groups to reach the last triangle, 1 021.
        ImportedScene s1024 = strip(kMaxSkeletonBones);
        c = cook(s1024, "split_1024");
        if (c.loaded) checkSkinning(c, s1024.meshes[0], wrong, overfull);
        CHECK(c.loaded && c.asset.submeshes.size() == 9 && overfull == 0 && wrong == 0,
              "a submesh weighting all 1 024 bones splits into 9 of at most 128, skinning unchanged "
              "(%zu submeshes, %d over, %d wrong; %s)", c.loaded ? c.asset.submeshes.size() : (size_t)0, overfull, wrong,
              c.result.error.c_str());

        // 128 is not split: the limit is "more than 128". And one section
        // weighting the whole palette gets no map: the palette is one upload.
        ImportedScene s128 = strip(128);
        c = cook(s128, "split_128");
        CHECK(c.loaded && c.asset.submeshes.size() == 1 && c.asset.submeshes[0].boneMapCount == 0 && !hasNote(c, "split"),
              "a submesh weighting exactly 128 bones stays whole, with no map (%zu)",
              c.loaded ? c.asset.submeshes.size() : (size_t)0);

    // ── 6d. Maps only where they send less (WO-053 part 3) ──────────────────
    // A draw uploads its map; a mesh without maps uploads its whole palette
    // once. On a skeleton that fits one draw, maps are written only when the
    // sections' maps (a repeat of the one before costs nothing) total fewer
    // matrices than the skeleton. skinned_bench measured why: a 65-bone
    // humanoid in four overlapping sections sent 63% more bone bytes with maps.
    std::printf("6d. maps only where they send less\n");
    {   // (inside 6c's block, for its strip())
        // Three sections of a 65-bone strip, overlapping by their seams:
        // about 75 matrices with maps against 65 without. No maps, and every
        // corner's joints are its source vertex's skeleton bones.
        ImportedScene s = strip(65);
        Mesh& m = s.meshes[0];
        m.submeshes = {{0, 60, 0}, {60, 60, 0}, {120, (uint32_t)m.indices.size() - 120, 0}};
        Cooked c = cook(s, "maps_cost_more");
        int wrong = 0;
        bool noMaps = c.loaded && c.asset.submeshes.size() == 3 && c.asset.boneMap.empty();
        for (size_t si = 0; noMaps && si < 3; ++si) {
            const auto& sm = c.asset.submeshes[si];
            noMaps &= sm.boneMapCount == 0;
            for (uint32_t i = sm.indexOffset; i < sm.indexOffset + sm.indexCount; ++i) {
                const V68 v = skv(c.asset, idx(c.asset, i));
                const uint32_t src = m.indices[i];
                wrong += v.j[0] != m.joints[src][0] || v.j[1] != m.joints[src][1] || !near(v.w[0], 0.75f);
            }
        }
        CHECK(noMaps && wrong == 0 && c.asset.header.vertexCount == 65 && hasNote(c, "no bone maps"),
              "overlapping sections whose maps would send more get none: joints index the skeleton, no vertex "
              "copied, and the cook says so (%d wrong, %u vertices)", wrong, c.loaded ? c.asset.header.vertexCount : 0u);

        // One section weighting 2 of 65 bones: a map of 2 beats the palette.
        c = cook(impcontract::build::rig(65), "maps_cost_less");
        CHECK(c.loaded && c.asset.submeshes.size() == 1 && c.asset.submeshes[0].boneMapCount == 2 &&
              c.asset.boneMap == std::vector<uint16_t>({0, 64}) && !hasNote(c, "no bone maps"),
              "a section weighting 2 of 65 bones gets its map of 2 (%u)",
              c.loaded && !c.asset.submeshes.empty() ? c.asset.submeshes[0].boneMapCount : 0u);
    }
    }

    // ── 7. A mesh with no weights in a skinned scene: bound, not dropped ────
    std::printf("7. rigid meshes in a skinned scene\n");
    {
        ImportedScene s = impcontract::expected(Case::SkinnedColumn);
        s.meshes.push_back(impcontract::build::triangle());
        s.meshes[1].name = "Hat";
        s.nodes.push_back(impcontract::build::node("Spine", 0, impcontract::build::translation(0, 0.5f, 0), {}));
        s.nodes.push_back(impcontract::build::node("HatNode", 1, impcontract::build::translation(0, 0.5f, 0), {1}));
        Cooked c = cook(s, "hat");
        const auto& a = c.asset;
        CHECK(c.loaded && a.header.vertexCount == 9, "the rigid mesh is cooked, not dropped (%u vertices)", a.header.vertexCount);
        const V68 h = skv(a, 7);                          // the hat's (1,0,0), placed at y = 1
        // Two bones and two sections (the column's two, the hat's one): maps
        // would send 3 matrices to the palette's 2, so none, and its joint is
        // the skeleton bone itself (WO-053).
        const bool unmapped = c.loaded && a.submeshes.size() == 2 && a.submeshes[1].boneMapCount == 0;
        CHECK(near3(h.px, h.py, h.pz, 1, 1, 0) && unmapped && h.j[0] == 1 && near(h.w[0], 1),
              "placed by its nodes and bound wholly to the nearest ancestor bone, 'Spine'");
        CHECK(hasNote(c, "'Hat' has no weights: bound rigidly to bone 'Spine'"), "and it says so");
    }

    // ── 8. Less losses are logged; the cook is deterministic ────────────────
    std::printf("8. notes and determinism\n");
    {
        Cooked c = cook(impcontract::expected(Case::Unrepresentable), "less");
        CHECK(c.result.success && hasNote(c, "not cooked (morph targets)") && hasNote(c, "not cooked (camera)"),
              "Less losses cook, and each is reported");
        auto bytes = [](const fs::path& p) { std::ifstream f(p, std::ios::binary);
                                             return std::vector<char>(std::istreambuf_iterator<char>(f), {}); };
        cook(impcontract::expected(Case::SkinnedColumn), "det_a");
        cook(impcontract::expected(Case::SkinnedColumn), "det_b");
        CHECK(bytes(g_dir / "out" / "det_a.cooked") == bytes(g_dir / "out" / "det_b.cooked"),
              "the same scene cooks to the same bytes");
    }

    fs::remove_all(g_dir);
    std::printf("%s (%d failure%s)\n", g_failures ? "FAILED" : "PASSED", g_failures, g_failures == 1 ? "" : "s");
    return g_failures ? 1 : 0;
}
