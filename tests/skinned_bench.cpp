// ── skinned_bench — 100 animated characters: what skinning costs a frame ─────
//
// Not a pass/fail test: the numbers WO-053 asked for, before and after bone
// maps, for 100 skinned characters drawn by the forward pipeline with a
// shadow-casting sun. Build it optimised:
//
//   cmake --build build-rel --target skinned_bench && build-rel/skinned_bench
//
// Per frame, the median of 41:
//   anim     AnimatorSystem::tick for the 100 entities (ozz sampling, local to
//            model, the palette write), on the job workers
//   render   ForwardPipeline::render on bgfx's Noop backend: recording only,
//            colour and shadow passes, the gathers included
//   bones    matrices uploaded per frame, colour + shadow, and the bytes (64 B
//            each), from SubmitStats
//
// Three paths, measured in one binary on the same characters:
//   before   no bone maps: one whole palette per item per pass. Exactly what
//            every skinned mesh did before WO-053 (the passes uploaded
//            `boneCount` matrices once per item; today's gather passes a
//            map-less palette straight through). A skeleton over 128 bones
//            has no "before": it was refused at cook.
//   maps     a map on every section, gathered per range: what parts 1 and 2
//            cooked for every skinned mesh.
//   after    what the cook writes now: on a skeleton of at most 128 bones,
//            maps only when the sections' maps send fewer matrices than the
//            palette (bone_maps.h), else none; over 128, maps.
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <memory>
#include <string>
#include <vector>

#include <bgfx/bgfx.h>
#include <bx/math.h>
#include <flecs.h>
#include <ozz/animation/offline/animation_builder.h>
#include <ozz/animation/offline/raw_animation.h>

#include "gpu_test_device.h"
#include "render/gpu_bgfx.h"

#include "animation/clip_registry.h"
#include "animation/ozz_bridge.h"
#include "animation/skeleton_registry.h"
#include "animation/skin_palette.h"
#include "components/animator.h"
#include "components/skinned_mesh.h"
#include "core/bone_limit.h"
#include "core/jobs/jobs.h"
#include "render/asset_registry.h"
#include "render/forward_pipeline.h"
#include "render/material_registry.h"
#include "render/render_context.h"
#include "render/texture_registry.h"
#include "render/world/cull_stream.h"
#include "render/world/frustum.h"
#include "systems/animator_system.h"

namespace {

constexpr int kCharacters = 100;
constexpr int kFrames     = 46;   // 5 warm-up, 41 measured

// A character: its skeleton's size and its sections' bone maps. An empty map
// list means one section and no maps (the "before" path).
struct Shape {
    const char* name;
    int bones;
    std::vector<std::vector<uint16_t>> maps;   // one per section; empty: unmapped
    int sectionsUnmapped = 1;                  // sections when unmapped
};

std::vector<uint16_t> run(int from, int to) {   // bones from .. to-1
    std::vector<uint16_t> m;
    for (int b = from; b < to; ++b) m.push_back((uint16_t)b);
    return m;
}

Skeleton makeSkeleton(int bones) {   // a chain: Hips, then each bone a child of the last
    Skeleton s;
    s.bones.resize((size_t)bones);
    for (int i = 0; i < bones; ++i) {
        s.bones[(size_t)i].name = "b" + std::to_string(i);
        s.bones[(size_t)i].parentIndex = i - 1;
        s.bones[(size_t)i].bindPosition = {0.0f, i ? 0.05f : 0.0f, 0.0f};
    }
    s.buildBoneMap();
    anim::buildOzzSkeleton(s);
    return s;
}

// A clip that MOVES every joint (a key at 0 and at 1 s, a different rotation
// each), so sampling and blending do real work, not ozz's rest-pose shortcut.
AnimClip makeClip(const Skeleton& skel) {
    AnimClip clip;
    ozz::animation::offline::RawAnimation raw;
    raw.duration = 1.0f;
    raw.tracks.resize((size_t)skel.ozz->num_joints());
    for (size_t j = 0; j < raw.tracks.size(); ++j) {
        auto& tr = raw.tracks[j];
        tr.translations.push_back({0.0f, {0.0f, 0.05f, 0.0f}});
        const float a = 0.01f * (float)(j % 13);
        tr.rotations.push_back({0.0f, ozz::math::Quaternion::identity()});
        tr.rotations.push_back({1.0f, ozz::math::Quaternion::FromAxisAngle({0, 0, 1}, a)});
        tr.scales.push_back({0.0f, ozz::math::Float3::one()});
    }
    ozz::animation::offline::AnimationBuilder builder;
    auto built = builder(raw);
    clip.name = "wave";
    clip.duration = 1.0f;
    clip.ozz = std::shared_ptr<const ozz::animation::Animation>(built.release(),
                                                                ozz::Deleter<ozz::animation::Animation>());
    return clip;
}

double median(std::vector<double> v) { std::sort(v.begin(), v.end()); return v[v.size() / 2]; }

struct Result { double animMs = 0, renderMs = 0; uint32_t colourBones = 0, shadowBones = 0, uploads = 0; };

Result measure(const Shape& sh, bool mapped) {
    // ── The animation side: 100 entities on one skeleton, one moving clip ──
    flecs::world ecs;
    SkeletonRegistry skeletons;
    AnimClipRegistry clips;
    AnimatorSystem sys;
    sys.init(ecs, skeletons, clips);
    const Skeleton skel = makeSkeleton(sh.bones);
    const SkeletonHandle sk = skeletons.add(Skeleton(skel));
    const AnimClipHandle ch = clips.add(makeClip(skel));
    std::vector<flecs::entity> ents;
    for (int c = 0; c < kCharacters; ++c) {
        Animator a{}; a.playing = true; a.looping = true; a.clip = ch; a.time = 0.01f * (float)c;
        SkinnedMesh s{}; s.skeleton = sk;
        ents.push_back(ecs.entity().set<Animator>(a).set<SkinnedMesh>(s));
    }

    // ── The render side: one mesh per character shape, 100 items ──────────
    AssetRegistry assets; TextureRegistry textures; MaterialRegistry materials;
    bgfx::VertexLayout layout;
    layout.begin().add(bgfx::Attrib::Position, 3, bgfx::AttribType::Float).end();
    static const float verts[9] = {0, 0, 0, 1, 0, 0, 0, 1, 0};
    static const uint16_t idx[3] = {0, 1, 2};
    const bgfx::VertexBufferHandle vbh = bgfx::createVertexBuffer(bgfx::makeRef(verts, sizeof verts), layout);
    const bgfx::IndexBufferHandle  ibh = bgfx::createIndexBuffer(bgfx::makeRef(idx, sizeof idx));
    const MaterialHandle mat = materials.addMaterial(Material{});
    Mesh mesh;
    mesh.vbh = gpu::fromBgfx(vbh); mesh.ibh = gpu::fromBgfx(ibh); mesh.indexCount = 3; mesh.material = mat;
    mesh.boundsMin = {-0.5f, -0.5f, -0.5f}; mesh.boundsMax = {0.5f, 0.5f, 0.5f};
    const int sections = mapped ? (int)sh.maps.size() : sh.sectionsUnmapped;
    for (int si = 0; si < sections; ++si) {
        SubmeshRange r{0, 3, mat};
        if (mapped) {
            r.boneMapOffset = (uint16_t)mesh.boneMap.size();
            r.boneMapCount  = (uint16_t)sh.maps[(size_t)si].size();
            mesh.boneMap.insert(mesh.boneMap.end(), sh.maps[(size_t)si].begin(), sh.maps[(size_t)si].end());
        }
        mesh.submeshes.push_back(r);
    }
    std::vector<RenderItem> items((size_t)kCharacters);
    for (int c = 0; c < kCharacters; ++c) {
        RenderItem& it = items[(size_t)c];
        bx::mtxTranslate(it.model.m, (float)(c % 10) * 2.0f - 9.0f, (float)(c / 10) * 2.0f - 9.0f, 0.0f);
        it.mesh = &mesh; it.material = mat; it.meshKey = 1; it.matKey = mat.id;
        it.hasBounds = true; it.boundsCenter = mesh.boundsCenter(); it.boundsSize = mesh.boundsSize();
    }
    LightItem sun;
    sun.type = LightType::Directional;
    sun.direction = bx::normalize(bx::Vec3{0.3f, -1.0f, 0.2f});
    sun.position = {0.0f, 50.0f, 0.0f};
    sun.castShadows = true;
    rworld::CullStreamStore stream;
    bgfx::ViewId cursor = 5;
    RenderContext rc{assets, textures, materials};
    rc.viewCursor = &cursor; rc.shadowViewId = 0;
    ForwardPipeline pipe;
    pipe.onAttach(rc);

    std::vector<double> animMs, renderMs;
    for (int f = 0; f < kFrames; ++f) {
        const auto t0 = std::chrono::steady_clock::now();
        sys.tick(1.0f / 60.0f);
        const auto t1 = std::chrono::steady_clock::now();
        // What extraction does: each item takes its entity's palette.
        for (int c = 0; c < kCharacters; ++c) {
            const SkinnedMesh& s = ents[(size_t)c].get<SkinnedMesh>();
            items[(size_t)c].boneMatrices = anim::skinPalettes().at(s.paletteSlot);
            items[(size_t)c].boneCount = sh.bones;
        }
        RenderView rv;
        const bx::Vec3 eye{0, 0, 30}, at{0, 0, 0}, up{0, 1, 0};
        bx::mtxLookAt(rv.view.m, eye, at, up);
        bx::mtxProj(rv.proj.m, 60.0f, 1.0f, 0.1f, 200.0f, bgfx::getCaps()->homogeneousDepth);
        rv.camPos = {eye.x, eye.y, eye.z, 1.0f};
        float vp[16]; bx::mtxMul(vp, rv.view.m, rv.proj.m);
        rworld::extractFrustumPlanes(vp, rv.frustum);
        rv.target.fb = BGFX_INVALID_HANDLE; rv.target.w = 64; rv.target.h = 64;
        rv.baseViewId = 1; rv.ambient = 0.25f;
        rv.items = {items.data(), items.size()};
        rv.lights = {&sun, 1};
        rworld::fillCullStream(rv.items, stream);
        rv.cull = stream.view();
        cursor = 5;
        const auto t2 = std::chrono::steady_clock::now();
        pipe.render(rv, rc);
        const auto t3 = std::chrono::steady_clock::now();
        bgfx::frame();
        if (f >= 5) {
            animMs.push_back(std::chrono::duration<double, std::milli>(t1 - t0).count());
            renderMs.push_back(std::chrono::duration<double, std::milli>(t3 - t2).count());
        }
    }
    const rdiag::SubmitStats& st = pipe.submitStats();
    Result r;
    r.animMs = median(animMs);
    r.renderMs = median(renderMs);
    r.colourBones = st.bonesUploaded;
    r.shadowBones = st.shadowBonesUploaded;
    r.uploads = st.bonePaletteUploads + st.boneMapGathers + st.shadowBonePaletteUploads;
    if (st.skinnedItems != (uint32_t)kCharacters || st.drawsDropped)
        std::printf("  WARNING: %u skinned items drawn of %d, %u draws dropped\n", st.skinnedItems, kCharacters,
                    st.drawsDropped);
    pipe.onDetach();
    bgfx::frame();
    mesh.vbh = {}; mesh.ibh = {};
    bgfx::destroy(ibh); bgfx::destroy(vbh);
    return r;
}

// The cook's choice (assets/cookers/mesh/bone_maps.cpp): on a skeleton that
// fits one draw, maps only when they send strictly fewer matrices, a section
// repeating the map before it costing nothing.
bool cookWritesMaps(const Shape& sh) {
    if (sh.bones > kMaxDrawBones) return true;
    size_t cost = 0;
    for (size_t i = 0; i < sh.maps.size(); ++i)
        if (i == 0 || sh.maps[i] != sh.maps[i - 1]) cost += sh.maps[i].size();
    return cost < (size_t)sh.bones;
}

void print(const char* shape, const char* path, const Result& r) {
    const uint32_t bones = r.colourBones + r.shadowBones;
    std::printf("  %-34s %-7s anim %6.3f ms  render %6.3f ms  uploads %5u  bones %6u (%4u + %4u)  %7.1f KB\n", shape,
                path, r.animMs, r.renderMs, r.uploads, bones, r.colourBones, r.shadowBones, bones * 64.0 / 1024.0);
}

}  // namespace

int main() {
    setvbuf(stdout, nullptr, _IONBF, 0);
    jobs::init();
    if (!initTestDevice()) return 1;
    std::printf("skinned_bench: %d characters, colour + shadow, Noop backend, %u job workers\n", kCharacters,
                jobs::workerCount());

    // The shapes. Maps are what the cook writes for such a character: each
    // section's bones, sorted. The humanoid's sections overlap the way a body,
    // head, hands and hair share the spine and neck.
    const Shape shapes[] = {
        {"prop: 20 bones, 1 section", 20, {run(0, 20)}, 1},
        {"humanoid: 65 bones, 1 section", 65, {run(0, 65)}, 1},
        {"humanoid: 65 bones, 4 sections", 65, {run(0, 46), run(40, 65), run(20, 40), run(50, 65)}, 4},
        {"humanoid sword: 65 bones, uses 12", 65, {run(20, 32)}, 1},
        {"rig: 128 bones, 1 section", 128, {run(0, 128)}, 1},
        {"rig: 300 bones, 3 sections", 300, {run(0, 128), run(125, 253), run(250, 300)}, 3},
        {"rig: 1024 bones, 9 sections", 1024,
         {run(0, 128), run(125, 253), run(250, 378), run(375, 503), run(500, 628), run(625, 753), run(750, 878),
          run(875, 1003), run(1000, 1024)}, 9},
    };
    for (const Shape& sh : shapes) {
        if (sh.bones <= kMaxDrawBones) {
            print(sh.name, "before", measure(sh, false));
            print(sh.name, "maps", measure(sh, true));
        } else {
            std::printf("  %-34s before  (refused at cook: more than %d bones)\n", sh.name, kMaxDrawBones);
        }
        const bool maps = cookWritesMaps(sh);
        print(sh.name, maps ? "after" : "after-0", measure(sh, maps));
    }
    std::printf("  (after-0: the cook writes no maps for this shape, so it takes the before path)\n");
    shutdownTestDevice();
    jobs::shutdown();
    return 0;
}
