// ── skinned_rig_test — a 300-bone rig, from a glTF file to the draw (WO-053) ──
//
// The bone-limit work changed four places at once: the cook splits a submesh
// that weights more than 128 bones, writes a bone map per submesh, rewrites
// the vertices' joints into it, and the renderer gathers palette[map[i]] per
// range. Each has its own unit test. This one runs them in a row on one rig,
// from a real file, and checks the result against the glTF spec's own skinning
// sum, Σ weight × jointWorld × inverseBind × position, computed here from the
// scene the file was written from:
//
//   1. impcontract::build::wideRig(300) — every bone weighted, one submesh
//      weighting all 300, a different skin matrix per bone at rest — is
//      written as a .gltf and read by the cgltf front end. The contract
//      suite's comparison (geometry skinned at rest, skeleton) passes.
//   2. The real MeshCooker cooks the FILE: v7, 300 bones, the submesh split
//      into draws of at most 128 bones whose maps cover the skeleton.
//   3. Every cooked corner, skinned at rest through its submesh's map and the
//      cooked bones, lands where the spec puts its source vertex.
//   4. The same, through skin::gatherBones — the renderer's gather — from a
//      300-bone palette built from the cooked bones: what one draw's uniform
//      holds skins every corner of that draw correctly.
//
// The rig binds every bone at a different place, so a joint on the wrong bone
// moves its vertex by at least a centimetre; rig() binds at rest, where every
// skin matrix is the identity and a wrong bone would be invisible.
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <set>
#include <string>
#include <vector>

#include <assetlib/mesh_asset.h>

#include "assets/cookers/mesh/mesh_cooker.h"
#include "assets/import/frontend_cgltf.h"
#include "core/bone_limit.h"
#include "gltf_writer.h"   // gltfw::write
#include "import_contract.h"
#include "render/pipeline/skin_gather.h"

static int g_failures = 0;
#define CHECK(c, ...) do { if (!(c)) { std::printf("  FAIL  " __VA_ARGS__); std::printf("\n"); ++g_failures; } \
                           else { std::printf("  ok    " __VA_ARGS__); std::printf("\n"); } } while (0)

namespace fs = std::filesystem;
using namespace imp;

namespace {

constexpr int kBones = 300;

Float3 add(Float3 a, Float3 b) { return {a.x + b.x, a.y + b.y, a.z + b.z}; }
Float3 scale(Float3 a, float s) { return {a.x * s, a.y * s, a.z * s}; }
bool near3(Float3 a, Float3 b) { return impcontract::detail::near3(a, b); }

// One cooked corner: its raw (bind-space) position, joints and weights.
struct CookedCorner { Float3 p; uint8_t j[4]; float w[4]; };
CookedCorner cornerAt(const assetlib::MeshAsset& a, uint32_t i) {
    uint32_t vi = 0;
    if (a.header.indexStride == 2) { uint16_t x; std::memcpy(&x, a.indexData.data() + i * 2, 2); vi = x; }
    else std::memcpy(&vi, a.indexData.data() + i * 4, 4);
    const uint8_t* vb = a.vertexData.data() + (size_t)vi * 68;
    CookedCorner c;
    float p[3];
    std::memcpy(p, vb, 12); std::memcpy(c.j, vb + 48, 4); std::memcpy(c.w, vb + 52, 16);
    c.p = {p[0], p[1], p[2]};
    return c;
}

}  // namespace

int main() {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    std::printf("skinned_rig_test: a %d-bone rig, file to draw\n", kBones);
    const fs::path dir = fs::temp_directory_path() / "skinned_rig_test";
    fs::remove_all(dir);
    fs::create_directories(dir);

    const ImportedScene want = impcontract::build::wideRig(kBones);
    const Mesh& wm = want.meshes[0];

    // The spec's answer, from the scene the file is written from: each bone's
    // skin matrix at rest (world × inverse bind), and each SOURCE vertex
    // skinned with it. Source vertices have distinct raw positions (x = 5 mm
    // × i), which is how a cooked corner finds its source below.
    std::vector<Float4x4> restM = worldsOf(want.skeleton->bones, &Bone::bindLocal);
    for (size_t b = 0; b < restM.size(); ++b) restM[b] = mul(restM[b], want.skeleton->bones[b].inverseBind);
    auto specRest = [&](size_t v) {
        Float3 r{0, 0, 0};
        const float w[4] = {wm.weights[v].x, wm.weights[v].y, wm.weights[v].z, wm.weights[v].w};
        for (int k = 0; k < 4; ++k)
            if (w[k] > 0) r = add(r, scale(transformPoint(restM[wm.joints[v][k]], wm.positions[v]), w[k]));
        return r;
    };
    auto sourceOf = [&](Float3 p) -> int {
        const int i = (int)std::lround(p.x / 0.005f);
        return i >= 0 && i < kBones && near3(wm.positions[(size_t)i], p) ? i : -1;
    };
    {
        // The rig does what it says: two neighbouring bones skin a point 1 cm
        // apart, so a wrong bone is seen.
        const Float3 o{0, 0, 0};
        CHECK(std::fabs(transformPoint(restM[2], o).x - transformPoint(restM[1], o).x) > 0.009f,
              "neighbouring bones' skin matrices differ by a centimetre at rest");
    }

    // ── 1. The file, through the front end and the contract suite ───────────
    std::printf("1. the glTF, through the cgltf front end\n");
    const fs::path file = dir / "rig300.gltf";
    std::ofstream(file) << gltfw::write(want);
    CgltfFrontend fe;
    const ImportResult t = fe.importScene(file, {});
    std::vector<std::string> why;
    if (t) {
        impcontract::detail::compareGeometry(t.scene(), want, why);
        impcontract::detail::compareSkeleton(t.scene(), want, why);
    }
    CHECK(t && why.empty(), "the import matches the rig: every corner skinned at rest, every bone%s%s",
          why.empty() ? "" : ": ", why.empty() ? (t ? "" : t.error().message.c_str()) : why[0].c_str());

    // ── 2. The real cooker, on the file ─────────────────────────────────────
    std::printf("2. cooked\n");
    const fs::path out = dir / "rig300.cooked";
    MeshCooker cooker;
    assetlib::CookContext ctx; ctx.sourcePath = file; ctx.outputPath = out;
    const assetlib::CookResult r = cooker.cook(ctx);
    assetlib::MeshAsset a;
    const bool loaded = r.success && assetlib::loadMesh(a, out);
    CHECK(loaded, "it cooks (%s)", r.error.c_str());
    if (!loaded) { std::printf("skinned_rig_test: %d failure(s)\n", g_failures + 1); return 1; }

    std::set<uint16_t> covered;
    bool mapsFit = true;
    uint32_t indices = 0;
    for (const auto& sm : a.submeshes) {
        mapsFit &= sm.boneMapCount >= 1 && sm.boneMapCount <= (uint16_t)kMaxDrawBones;
        for (uint16_t k = 0; k < sm.boneMapCount; ++k) covered.insert(a.boneMap[sm.boneMapOffset + k]);
        indices += sm.indexCount;
    }
    // A front end may keep bones above the skin's (the contract allows it): the
    // glTF reader keeps the scene's root, so 301.
    CHECK(a.header.version == 7 && a.header.boneCount >= (uint32_t)kBones && a.bones.size() == a.header.boneCount,
          "MeshAsset v%u with %u bones (the rig's %d and any root above them)", a.header.version, a.header.boneCount,
          kBones);
    // 298 triangles, 125 to a group of 128 bones: groups of 125, 125 and 48.
    CHECK(a.submeshes.size() == 3 && mapsFit && covered.size() == (size_t)kBones && indices == wm.indices.size() &&
              *covered.rbegin() < a.header.boneCount,
          "the one submesh is split into 3 draws of at most %d bones, together every bone and every index "
          "(%zu submeshes, %zu bones covered, %u of %zu indices)", kMaxDrawBones, a.submeshes.size(), covered.size(),
          indices, wm.indices.size());

    // ── 3. Every cooked corner, through its map ─────────────────────────────
    std::printf("3. the cooked corners, skinned at rest through their maps\n");
    std::vector<Float4x4> cookedRest(a.bones.size());
    {
        std::vector<Float4x4> world(a.bones.size());
        for (size_t b = 0; b < a.bones.size(); ++b) {
            Float4x4 local, inv;
            std::memcpy(local.m, a.bones[b].localBindMatrix, sizeof local.m);
            std::memcpy(inv.m, a.bones[b].inverseBindMatrix, sizeof inv.m);
            const int32_t p = a.bones[b].parentIndex;
            world[b] = p >= 0 && (size_t)p < b ? mul(world[(size_t)p], local) : local;
            cookedRest[b] = mul(world[b], inv);
        }
    }
    size_t corners = 0, strays = 0, orphans = 0, outside = 0;
    std::string first;
    for (size_t si = 0; si < a.submeshes.size(); ++si) {
        const auto& sm = a.submeshes[si];
        for (uint32_t i = sm.indexOffset; i < sm.indexOffset + sm.indexCount; ++i) {
            const CookedCorner c = cornerAt(a, i);
            const int src = sourceOf(c.p);
            if (src < 0) { ++orphans; continue; }
            Float3 got{0, 0, 0};
            for (int k = 0; k < 4; ++k) {
                if (c.w[k] <= 0) continue;
                if (c.j[k] >= sm.boneMapCount) { ++outside; continue; }
                got = add(got, scale(transformPoint(cookedRest[a.boneMap[sm.boneMapOffset + c.j[k]]], c.p), c.w[k]));
            }
            ++corners;
            const Float3 spec = specRest((size_t)src);
            if (!near3(got, spec)) {
                if (!strays++) first = "submesh " + std::to_string(si) + ", vertex " + std::to_string(src) + ": " +
                                       impcontract::detail::str(got) + ", want " + impcontract::detail::str(spec);
            }
        }
    }
    CHECK(corners == wm.indices.size() && strays == 0 && orphans == 0 && outside == 0,
          "every cooked corner lands where the spec skins its vertex (%zu corners, %zu off, %zu without a source, "
          "%zu joints outside their map%s%s)", corners, strays, orphans, outside, first.empty() ? "" : "; first: ",
          first.c_str());

    // ── 4. The renderer's gather ────────────────────────────────────────────
    // The palette the animator writes at rest is cookedRest, one mat4 per
    // cooked bone. Each submesh's draw uploads gatherBones(palette, map); a
    // corner's joint k then reads matrix j[k] of THAT upload.
    std::printf("4. through skin::gatherBones, draw by draw\n");
    const uint32_t paletteBones = (uint32_t)cookedRest.size();
    std::vector<float> palette((size_t)paletteBones * 16);
    for (size_t b = 0; b < cookedRest.size(); ++b) std::memcpy(&palette[b * 16], cookedRest[b].m, 16 * sizeof(float));
    std::vector<float> scratch((size_t)skin::kDrawBones * 16);
    size_t drawn = 0, wrong = 0, cut = 0;
    for (const auto& sm : a.submeshes) {
        const skin::Upload up = skin::gatherBones(palette.data(), paletteBones, a.boneMap.data() + sm.boneMapOffset,
                                                  sm.boneMapCount, scratch.data());
        cut += up.count != sm.boneMapCount;
        for (uint32_t i = sm.indexOffset; i < sm.indexOffset + sm.indexCount; ++i) {
            const CookedCorner c = cornerAt(a, i);
            const int src = sourceOf(c.p);
            if (src < 0) continue;
            Float3 got{0, 0, 0};
            for (int k = 0; k < 4; ++k) {
                if (c.w[k] <= 0 || c.j[k] >= up.count) continue;
                Float4x4 m;
                std::memcpy(m.m, up.matrices + (size_t)c.j[k] * 16, sizeof m.m);
                got = add(got, scale(transformPoint(m, c.p), c.w[k]));
            }
            ++drawn;
            wrong += !near3(got, specRest((size_t)src));
        }
    }
    CHECK(drawn == wm.indices.size() && wrong == 0 && cut == 0,
          "each draw's gathered bones skin every corner of that draw where the spec puts it (%zu corners, %zu off, "
          "%zu uploads cut short)", drawn, wrong, cut);

    fs::remove_all(dir);
    std::printf("skinned_rig_test: %d failure(s)\n", g_failures);
    return g_failures ? 1 : 0;
}
