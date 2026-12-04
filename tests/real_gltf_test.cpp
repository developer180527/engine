// ── real_gltf_test — a skinned, animated glTF from a real exporter (WO-036) ──
//
// Every other glTF the tests read is written by the tests themselves, so it can
// only be as wrong as the test's own idea of glTF. This one is not:
// tests/fixtures/gltf/CesiumMan.glb is the Khronos sample character, exported by
// COLLADA2GLTF (Cesium, CC-BY 4.0; see tests/fixtures/gltf/README.md). It is a
// file the WO-014 reader was not written against, and it has what the written
// fixtures do not: a Z-up conversion and an armature ABOVE the joints, a skinned
// mesh node whose own transform the spec says to ignore, 19 joints, and one
// unnamed clip with 57 channels.
//
// The reader is checked against a second opinion computed here, straight from
// the glTF spec with cgltf's own low-level helpers (accessor reads,
// cgltf_node_transform_world), none of the front end's code:
//   1. The file's facts: joint, channel and key-time counts.
//   2. Every vertex skinned at rest, Σ weight × jointWorld × inverseBind × p,
//      must be a corner the reader's scene skins to the same place; and he
//      stands up +Y, a person's height, feet on the ground.
//   3. Every joint's world position at the clip's first and last key, posed
//      from the file's own samplers, must be where the reader's clip puts it.
//   4. It cooks: MeshAsset v6, every bone, the clip with all its tracks mapped.
// (Assimp is not the second opinion: its glTF importer is not built, and
// turning it on would ship a second glTF parser to test the first.)
// The editor check (it walks, upright, the right way round) is the user's eye.
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <set>
#include <string>
#include <vector>

#include "assets/cookers/mesh/mesh_cooker.h"
#include "assets/import/frontend_cgltf.h"
#include "import_contract.h"
#include <assetlib/mesh_asset.h>
#include <cgltf.h>

namespace fs = std::filesystem;
using namespace imp;

static int g_failures = 0;
#define CHECK(c, ...) do { if (!(c)) { std::printf("  FAIL  " __VA_ARGS__); std::printf("\n"); ++g_failures; } \
                           else { std::printf("  ok    " __VA_ARGS__); std::printf("\n"); } } while (0)

static const fs::path kFile = fs::path(ENGINE_SOURCE_DIR) / "tests/fixtures/gltf/CesiumMan.glb";

int main() {
    std::printf("real_gltf_test: %s\n", kFile.string().c_str());

    // ── 1. The file's facts, read by cgltf directly ─────────────────────────
    cgltf_options o{}; cgltf_data* d = nullptr;
    const bool parsed = cgltf_parse_file(&o, kFile.string().c_str(), &d) == cgltf_result_success
                     && cgltf_load_buffers(&o, d, kFile.string().c_str()) == cgltf_result_success;
    CHECK(parsed && d->skins_count == 1 && d->animations_count == 1 && d->meshes_count == 1,
          "the fixture is there, with one skin, one animation and one mesh");
    if (!parsed) { if (d) cgltf_free(d); std::printf("real_gltf_test: 1 failure(s)\n"); return 1; }
    const cgltf_skin& skin = d->skins[0];
    const cgltf_animation& anim = d->animations[0];
    float fileDuration = 0;
    for (size_t k = 0; k < anim.samplers_count; ++k) fileDuration = std::max(fileDuration, anim.samplers[k].input->max[0]);

    // ── The cgltf front end ─────────────────────────────────────────────────
    const ImportResult cg = CgltfFrontend().importScene(kFile, {});
    CHECK(cg, "the cgltf front end reads it (%s)", cg ? "" : cg.error().message.c_str());
    if (!cg) { cgltf_free(d); std::printf("real_gltf_test: %d failure(s)\n", g_failures); return 1; }
    const ImportedScene& s = cg.scene();
    const std::vector<Violation> bad = checkScene(s);
    CHECK(bad.empty(), "the scene is well formed (%zu violation(s)%s%s)", bad.size(),
          bad.empty() ? "" : ": ", bad.empty() ? "" : (std::string(bad[0].check) + " " + bad[0].detail).c_str());

    bool wrong = false;
    for (const Dropped& dr : s.dropped) {
        std::printf("        dropped (%s): %s\n", dr.effect == Dropped::Effect::Wrong ? "wrong" : "less", dr.what.c_str());
        wrong |= dr.effect == Dropped::Effect::Wrong;
    }
    CHECK(!wrong, "nothing it drops is Wrong, so the cook is not refused");

    const size_t bones = s.skeleton ? s.skeleton->bones.size() : 0;
    // The joints, plus their ancestors Z_UP and Armature, plus the root: the
    // conversion above the armature is kept, not flattened away.
    CHECK(bones >= skin.joints_count + 2, "skeleton: %zu bone(s), the file's %zu joints and their ancestors", bones, skin.joints_count);
    CHECK(s.meshes.size() == 1 && s.meshes[0].weights.size() == s.meshes[0].positions.size(),
          "one mesh, weighted at every vertex");
    CHECK(s.clips.size() == 1 && s.clips[0].name == "CesiumMan", "one clip, named after the file (it is unnamed in it)");
    size_t tracks = 0;
    if (s.clips.size() == 1) for (const Track& t : s.clips[0].tracks)
        tracks += !t.translation.empty() + !t.rotation.empty() + !t.scale.empty();
    CHECK(tracks == anim.channels_count, "every one of the file's %zu channels is read (%zu)", anim.channels_count, tracks);
    CHECK(s.clips.size() == 1 && std::fabs(s.clips[0].duration - fileDuration) < 1e-4f,
          "the clip lasts %.3f s, as the file's key times say", fileDuration);

    // ── 2. Skinned at rest: the spec's sum, against the reader's scene ──────
    auto world = [](const cgltf_node* n) { Float4x4 m; cgltf_node_transform_world(n, m.m); return m; };
    // Points are matched within 1 mm, not by rounding each to a 1 mm grid and
    // comparing the grid cells: two sums a hair apart straddle a cell edge, and
    // the test and the reader compute the same sum with different operation
    // order (and GCC/Clang on Linux contract multiply-adds into FMAs where
    // Apple clang does not). The grid version failed 36-46 of 14016 corners on
    // the Linux legs with nothing wrong (WO-038).
    constexpr float kTol = 1e-3f;
    struct PointSet {
        std::map<std::array<long, 3>, std::vector<Float3>> cells;
        static std::array<long, 3> cell(Float3 v) {
            auto c = [](float f) { return (long)std::floor(f / kTol); };
            return {c(v.x), c(v.y), c(v.z)};
        }
        void add(Float3 v) { cells[cell(v)].push_back(v); }
        bool near(Float3 v) const {   // any point within kTol on every axis
            const auto c = cell(v);
            for (long dx = -1; dx <= 1; ++dx) for (long dy = -1; dy <= 1; ++dy) for (long dz = -1; dz <= 1; ++dz) {
                auto it = cells.find({c[0] + dx, c[1] + dy, c[2] + dz});
                if (it == cells.end()) continue;
                for (const Float3& p : it->second)
                    if (std::fabs(p.x - v.x) <= kTol && std::fabs(p.y - v.y) <= kTol && std::fabs(p.z - v.z) <= kTol)
                        return true;
            }
            return false;
        }
    };
    std::vector<Float4x4> jointSkin(skin.joints_count);          // jointWorld × inverseBind
    for (size_t j = 0; j < skin.joints_count; ++j) {
        Float4x4 ibm; cgltf_accessor_read_float(skin.inverse_bind_matrices, j, ibm.m, 16);
        jointSkin[j] = mul(world(skin.joints[j]), ibm);
    }
    PointSet fileRest;
    std::vector<Float3> filePoints;
    Float3 lo{1e9f, 1e9f, 1e9f}, hi{-1e9f, -1e9f, -1e9f};
    for (size_t pi = 0; pi < d->meshes[0].primitives_count; ++pi) {
        const cgltf_primitive& prim = d->meshes[0].primitives[pi];
        const cgltf_accessor *P = nullptr, *J = nullptr, *W = nullptr;
        for (size_t a = 0; a < prim.attributes_count; ++a) {
            const cgltf_attribute& at = prim.attributes[a];
            if (at.type == cgltf_attribute_type_position) P = at.data;
            if (at.type == cgltf_attribute_type_joints && at.index == 0) J = at.data;
            if (at.type == cgltf_attribute_type_weights && at.index == 0) W = at.data;
        }
        for (size_t v = 0; P && J && W && v < P->count; ++v) {
            Float3 p; cgltf_accessor_read_float(P, v, &p.x, 3);
            cgltf_uint j[4]; cgltf_accessor_read_uint(J, v, j, 4);
            float w[4]; cgltf_accessor_read_float(W, v, w, 4);
            Float3 r{0, 0, 0};
            for (int k = 0; k < 4; ++k) {
                const Float3 q = transformPoint(jointSkin[j[k]], p);
                r = {r.x + w[k] * q.x, r.y + w[k] * q.y, r.z + w[k] * q.z};
            }
            fileRest.add(r); filePoints.push_back(r);
            lo = {std::min(lo.x, r.x), std::min(lo.y, r.y), std::min(lo.z, r.z)};
            hi = {std::max(hi.x, r.x), std::max(hi.y, r.y), std::max(hi.z, r.z)};
        }
    }
    // Both directions: every corner the reader produced is at a file vertex, and
    // every file vertex is reached by some corner (nothing dropped or collapsed).
    size_t corners = 0, strays = 0, unreached = 0;
    PointSet readRest;
    for (const auto& t : impcontract::detail::soup(s))
        for (const auto& c : t.c) { ++corners; readRest.add(c.rest); strays += !fileRest.near(c.rest); }
    for (const Float3& p : filePoints) unreached += !readRest.near(p);
    CHECK(corners > 0 && strays == 0 && unreached == 0,
          "every vertex, skinned at rest, lands where the spec puts it, within 1 mm "
          "(%zu of %zu corners off; %zu of %zu file vertices unreached)",
          strays, corners, unreached, filePoints.size());
    const float h = hi.y - lo.y;
    std::printf("        skinned at rest: %s to %s\n", impcontract::detail::str(lo).c_str(), impcontract::detail::str(hi).c_str());
    // In a T-pose, so his arm span is close to his height; lying down, or on his
    // face, the height would be along X or Z.
    CHECK(h > 1.2f && h < 2.0f && h >= hi.x - lo.x && h > 3 * (hi.z - lo.z) && std::fabs(lo.y) < 0.05f,
          "he stands up +Y, a person's height (%.2f m), feet on the ground", h);

    // ── 3. The clip: every joint where the file's samplers put it ──────────
    // Pose the file's own nodes from each channel's first (then last) key, and
    // ask cgltf for the joint's world origin.
    if (s.skeleton && s.clips.size() == 1) {
        size_t off = 0; std::string first;
        for (bool last : {false, true}) {
            for (size_t c = 0; c < anim.channels_count; ++c) {
                const cgltf_animation_channel& ch = anim.channels[c];
                const size_t k = last ? ch.sampler->input->count - 1 : 0;
                cgltf_node* n = ch.target_node;
                if (ch.target_path == cgltf_animation_path_type_translation) { cgltf_accessor_read_float(ch.sampler->output, k, n->translation, 3); n->has_translation = 1; }
                if (ch.target_path == cgltf_animation_path_type_rotation)    { cgltf_accessor_read_float(ch.sampler->output, k, n->rotation, 4);    n->has_rotation = 1; }
                if (ch.target_path == cgltf_animation_path_type_scale)       { cgltf_accessor_read_float(ch.sampler->output, k, n->scale, 3);       n->has_scale = 1; }
            }
            const float t = last ? fileDuration : 0.0f;
            for (size_t j = 0; j < skin.joints_count; ++j) {
                const std::string nm = skin.joints[j]->name ? skin.joints[j]->name : "";
                const auto& bs = s.skeleton->bones;
                size_t bi = 0; while (bi < bs.size() && bs[bi].name != nm) ++bi;
                const Float3 want = transformPoint(world(skin.joints[j]), {0, 0, 0});
                const Float3 got = bi < bs.size() ? transformPoint(impcontract::detail::posedWorld(bs, s.clips[0], bi, t), {0, 0, 0}) : Float3{1e9f, 0, 0};
                if (!impcontract::detail::near3(got, want)) { if (!off++) first = nm + " at " + std::to_string(t) + " s: " + impcontract::detail::str(got) + ", want " + impcontract::detail::str(want); }
            }
        }
        CHECK(off == 0, "every joint, at the clip's first and last key, is where the file's samplers put it (%zu off%s%s)",
              off, off ? "; first: " : "", first.c_str());
    }
    cgltf_free(d);

    // ── 4. It cooks ─────────────────────────────────────────────────────────
    const fs::path out = fs::temp_directory_path() / "real_gltf_test_CesiumMan.cooked";
    fs::remove(out);
    MeshCooker cooker;
    assetlib::CookContext ctx; ctx.sourcePath = kFile; ctx.outputPath = out;
    const assetlib::CookResult r = cooker.cook(ctx);
    assetlib::MeshAsset a;
    const bool loaded = r.success && assetlib::loadMesh(a, out);
    CHECK(loaded, "it cooks (%s)", r.error.c_str());
    if (loaded) {
        CHECK(a.header.version == 7 && a.header.boneCount == bones && !a.skeletonBlob.empty(),
              "as MeshAsset v%u with %u bone(s) and a skeleton", a.header.version, a.header.boneCount);
        // The bounds are what the renderer culls with and what the editor's
        // spawn scales and grounds by, so they must be where he DRAWS: skinned
        // at rest, standing up +Y with his feet at 0. Bounds of the raw
        // bind-space (Z-up) vertices laid the box on its side and floated him.
        const float* bn = a.header.boundsMin; const float* bx = a.header.boundsMax;
        std::printf("        cooked bounds: (%.3f, %.3f, %.3f) to (%.3f, %.3f, %.3f)\n", bn[0], bn[1], bn[2], bx[0], bx[1], bx[2]);
        CHECK(std::fabs(bn[0] - lo.x) < 1e-3f && std::fabs(bn[1] - lo.y) < 1e-3f && std::fabs(bn[2] - lo.z) < 1e-3f &&
              std::fabs(bx[0] - hi.x) < 1e-3f && std::fabs(bx[1] - hi.y) < 1e-3f && std::fabs(bx[2] - hi.z) < 1e-3f,
              "the cooked bounds are his skinned-at-rest box, feet at y = %.3f", bn[1]);
        // The cooked BYTES, skinned at rest the way the renderer does it: each
        // corner's joints through its submesh's bone map to the cooked bones,
        // or straight to the bones when the cook wrote no map (a skeleton of
        // at most 128 whose maps would send more, WO-053). Every corner lands
        // on a file vertex, and every file vertex is reached.
        {
            std::vector<Float4x4> world(a.bones.size()), restM(a.bones.size());
            for (size_t b = 0; b < a.bones.size(); ++b) {
                Float4x4 local, inv;
                std::memcpy(local.m, a.bones[b].localBindMatrix, sizeof local.m);
                std::memcpy(inv.m, a.bones[b].inverseBindMatrix, sizeof inv.m);
                const int32_t p = a.bones[b].parentIndex;
                world[b] = p >= 0 && (size_t)p < b ? imp::mul(world[(size_t)p], local) : local;
                restM[b] = imp::mul(world[b], inv);
            }
            PointSet cookedRest;
            size_t cookedCorners = 0, cookedStrays = 0, badMap = 0;
            for (const auto& sm : a.submeshes) {
                for (uint32_t i = sm.indexOffset; i < sm.indexOffset + sm.indexCount; ++i) {
                    uint32_t vi = 0;
                    if (a.header.indexStride == 2) { uint16_t x; std::memcpy(&x, a.indexData.data() + i * 2, 2); vi = x; }
                    else std::memcpy(&vi, a.indexData.data() + i * 4, 4);
                    const uint8_t* vb = a.vertexData.data() + (size_t)vi * 68;
                    float p[3], w[4]; uint8_t j[4];
                    std::memcpy(p, vb, 12); std::memcpy(j, vb + 48, 4); std::memcpy(w, vb + 52, 16);
                    Float3 r{0, 0, 0};
                    for (int k = 0; k < 4; ++k) {
                        if (w[k] <= 0) continue;
                        const bool mapped = sm.boneMapCount > 0;
                        if (mapped ? j[k] >= sm.boneMapCount : j[k] >= a.bones.size()) { ++badMap; continue; }
                        const uint32_t bone = mapped ? a.boneMap[sm.boneMapOffset + j[k]] : j[k];
                        const Float3 q = transformPoint(restM[bone], {p[0], p[1], p[2]});
                        r = {r.x + w[k] * q.x, r.y + w[k] * q.y, r.z + w[k] * q.z};
                    }
                    ++cookedCorners; cookedRest.add(r); cookedStrays += !fileRest.near(r);
                }
            }
            size_t cookedUnreached = 0;
            for (const Float3& fp : filePoints) cookedUnreached += !cookedRest.near(fp);
            CHECK(cookedCorners > 0 && badMap == 0 && cookedStrays == 0 && cookedUnreached == 0,
                  "the cooked mesh, skinned at rest through its bone maps, lands on the file's vertices "
                  "(%zu of %zu corners off, %zu joints outside a map, %zu file vertices unreached)",
                  cookedStrays, cookedCorners, badMap, cookedUnreached);
        }
        CHECK(a.clips.size() == 1 && a.clips[0].mappedTracks == a.clips[0].totalTracks && a.clips[0].mappedTracks > 0,
              "one clip, all %d track(s) mapped to bones", a.clips.empty() ? 0 : a.clips[0].totalTracks);
    }
    fs::remove(out);

    // ── 5. The cooked bytes do not depend on the asset's id (WO-118) ────────
    // The cache keys a cook by its inputs, and an asset's uuid is not one: a
    // teammate's project, or a second project on this machine, gives the same
    // file another uuid and gets this cook from the cache. So the bytes must
    // not hold it. The sibling texture was named "<uuid>_t0.ctex", and the
    // mesh records that name, so no two projects cooked the same bytes.
    {
        auto cookUnder = [&](const char* id, std::map<std::string, std::string>& files) {
            const fs::path dir = fs::temp_directory_path() / (std::string("real_gltf_test_id_") + id);
            fs::remove_all(dir); fs::create_directories(dir);
            // The id given, as an in-process cook gives it: a worker's never
            // had it, so it hid that the cooker wrote it into the header.
            assetlib::CookContext c; c.sourcePath = kFile; c.outputPath = dir / (std::string(id) + ".cooking");
            c.uuid = assetlib::UUID::fromString(id);
            const bool ok = MeshCooker{}.cook(c).success;
            for (const auto& e : fs::directory_iterator(dir)) {
                std::ifstream f(e.path(), std::ios::binary);
                std::string bytes((std::istreambuf_iterator<char>(f)), {});
                const std::string name = e.path().filename().string();
                files[name.rfind(id, 0) == 0 && e.path().extension() == ".cooking" ? "(primary)" : name] = bytes;
            }
            fs::remove_all(dir);
            return ok;
        };
        std::map<std::string, std::string> a1, a2;
        const bool ok = cookUnder("5be5bcec-2ba2-442d-9a5d-ded05d9e5ac4", a1) &&
                        cookUnder("97b176b9-ff45-456c-8ebd-c933270787fb", a2);
        std::string names;
        for (const auto& [n, b] : a1) names += n + " ";
        CHECK(ok && a1.size() > 1 && a1 == a2,
              "the same file cooked under two ids gives the same files, byte for byte (%s)", names.c_str());
    }

    // ── 6. A sibling already there is used, never written over (BUG-0200) ──
    // The sibling is named by its content, so a second mesh with the same
    // texture (or this mesh's next cook) finds it in place, and the cache
    // places it as a READ-ONLY HARDLINK to its blob. The cooker opened it to
    // write: that failed, and the slot was left empty in a cook that reported
    // success. Here the cache's placement is made by hand, a blob outside the
    // folder linked in read-only, and a second asset cooked into the folder.
    {
        const fs::path dir  = fs::temp_directory_path() / "real_gltf_test_sibling";
        const fs::path blobs = fs::temp_directory_path() / "real_gltf_test_sibling_blobs";
        auto clear = [&](const fs::path& d) {
            std::error_code ec;
            if (fs::exists(d, ec))
                for (const auto& e : fs::recursive_directory_iterator(d, ec))
                    fs::permissions(e.path(), fs::perms::owner_write, fs::perm_options::add, ec);
            fs::remove_all(d, ec);
        };
        clear(dir); clear(blobs);
        fs::create_directories(dir); fs::create_directories(blobs);
        auto readAll = [](const fs::path& p) {
            std::ifstream f(p, std::ios::binary);
            return std::string((std::istreambuf_iterator<char>(f)), {});
        };
        auto cookAs = [&](const char* id) {
            assetlib::CookContext c; c.sourcePath = kFile; c.outputPath = dir / (std::string(id) + ".cooking");
            return MeshCooker{}.cook(c);
        };
        // The texture slot the cooked mesh names, or "".
        auto texOf = [&](const char* id) -> std::string {
            assetlib::MeshAsset m;
            if (!assetlib::loadMesh(m, dir / (std::string(id) + ".cooking")) || m.materials.empty()) return {};
            return (m.materials[0].flags & assetlib::kMatFlag_HasBaseColor) ? m.materials[0].baseColorPath : "";
        };
        // As the cache materializes a file: the blob read-only, and the
        // folder's name a hardlink to it.
        auto placeAsCache = [&](const fs::path& sibling, const fs::path& blob, const std::string& bytes) {
            std::error_code ec;
            fs::remove(sibling, ec);
            { std::ofstream(blob, std::ios::binary) << bytes; }
            fs::permissions(blob, fs::perms::owner_write | fs::perms::group_write | fs::perms::others_write,
                            fs::perm_options::remove, ec);
            fs::create_hard_link(blob, sibling, ec);
            return !ec;
        };

        const assetlib::CookResult first = cookAs("first");
        const std::string tex = texOf("first");
        CHECK(first.success && !tex.empty(), "the first mesh cooks with its texture (%s)", tex.c_str());
        const fs::path sibling = dir / tex;
        const std::string good = readAll(sibling);

        // 6a. The right bytes, in place as the cache leaves them.
        const bool linked = placeAsCache(sibling, blobs / "blob", good);
        const assetlib::CookResult second = cookAs("second");
        CHECK(linked && second.success && texOf("second") == tex,
              "a second mesh with the same texture keeps it when the file is a read-only cache link "
              "(cook %s, slot '%s'%s)", second.success ? "ok" : second.error.c_str(), texOf("second").c_str(),
              linked ? "" : ", the link could not be made");
        CHECK(readAll(blobs / "blob") == good, "and the cache's blob is not written through the link");
        std::error_code eqEc;
        CHECK(fs::equivalent(sibling, blobs / "blob", eqEc),
              "the file already there with the right bytes is used as it is: still the cache's link");

        // 6b. Wrong bytes under the name (a damaged copy), read-only, linked:
        // replaced by the right ones, and the blob it was linked to untouched.
        const std::string bad = good.substr(0, good.size() / 2);
        const bool linked2 = placeAsCache(sibling, blobs / "damaged", bad);
        const assetlib::CookResult third = cookAs("third");
        CHECK(linked2 && third.success && texOf("third") == tex && readAll(sibling) == good,
              "a damaged copy under the name is replaced with the right bytes (cook %s)",
              third.success ? "ok" : third.error.c_str());
        CHECK(readAll(blobs / "damaged") == bad, "without writing through to what it was linked to");

        int leftovers = 0;
        for (const auto& e : fs::directory_iterator(dir))
            if (e.path().extension() == ".writing") ++leftovers;
        CHECK(leftovers == 0, "no private copy is left behind (%d)", leftovers);
        clear(dir); clear(blobs);
    }

    std::printf("real_gltf_test: %d failure(s)\n", g_failures);
    return g_failures ? 1 : 0;
}
