// renderer_compare_test — bgfx and wgpu draw the same scenes (WO-146), and
// librhi where it is built (WO-090).
//
// Each reference scene (render_scenes.h, the golden test's, and a rotated cube
// and two skinned quads besides) is drawn by the bgfx renderer, then by the wgpu
// one, both offscreen at kSize x kSize from the same view, and read back
// through the `capture` shape. The images must match: a pixel is wrong when a
// channel differs by more than kChannel, and a scene fails when more than
// kWrongShare of its pixels are wrong. The renderers share extraction, culling,
// the light and shadow set-up and the CPU colour reference, and their shaders
// are the same arithmetic, so what differs is rasterisation at edges.
//
// Beside the images, each scene's submit counters and GPU time are printed
// side by side, averaged over kTimedFrames (bgfx's timer queries, wgpu's
// timestamp queries); recorded in WO-146's log.
//
// Built with game UI, a game's screen UI, UI over a scene and a UI panel in
// the world are compared the same way (WO-148).
//
// Built with the cook stack, one scene is a mesh the mesh cooker cooks once
// from an .obj, loaded from that file by each renderer through the runtime's
// own loader: all three draw the same cooked file (WO-090).
//
// Built with the librhi renderer (forward-librhi), it draws every scene too,
// and is held to wgpu's image by the same rule, with its counters and GPU
// time printed beside the others, and one more view: the first scene graded
// by a LUT and crossed by debug lines, on wgpu and librhi alike. With game UI
// too, its UI cases are held to wgpu's (WO-153).
//
// No GPU, or no wgpu adapter: exit 77, reported as skipped.
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <functional>
#include <string>
#include <vector>

#include <bgfx/bgfx.h>
#include <bx/math.h>
#include <flecs.h>

#include "animation/skeleton.h"
#include "animation/skeleton_registry.h"
#include "animation/skin_palette.h"
#include "components/skinned_mesh.h"
#include "render/asset_registry.h"
#include "render/gpu.h"
#include "render/material_registry.h"
#include "render/mesh.h"
#include "render/primitive_library.h"
#include "render/renderer.h"
#include "render/submit_stats.h"
#include "render/texture_registry.h"
#include "render/view_math.h"
#include "render/wgpu/wgpu_forward.h"
#include "render/wgpu/wgpu_renderer.h"
#include "render_scenes.h"
#if ENGINE_COMPARE_LIBRHI
#include <memory>
#include "core/cube_lut.h"
#include "core/debug_draw.h"
#endif
#if ENGINE_COMPARE_COOKS
#include <filesystem>
#include <fstream>
#include "assets/asset_storage.h"
#include "assets/cookers/mesh/mesh_cooker.h"
#include "assets/loaders/mesh_loader.h"
#endif
#if ENGINE_COMPARE_LIBRHI
#include "render/librhi/librhi_forward.h"
#include "render/librhi/librhi_renderer.h"
#endif

#include <assetlib/mesh_asset.h>

#if ENGINE_WITH_GAME_UI
#include <fstream>
#include <iterator>
#include <type_traits>
#include <libgui.h>
#endif

namespace {

constexpr int kSize = 256;
constexpr int kChannel = 6;              // per channel, of 255: the golden test's
constexpr double kWrongShare = 0.01;     // of a scene's pixels
constexpr int kTimedFrames = 30;
constexpr int kSkip = 77;
// bgfx's scene view clears to this (renderer/targets.cpp); wgpu is given it.
constexpr float kClear[4] = {0.102f, 0.102f, 0.102f, 1.0f};

int g_failures = 0;
#define CHECK(c, ...) do { if (!(c)) { std::printf("  FAIL  " __VA_ARGS__); std::printf("\n"); ++g_failures; } \
                           else { std::printf("  ok    " __VA_ARGS__); std::printf("\n"); } } while (0)

// A rotated cube on a plane under a shadow-casting sun: the case BUG-0276 hid.
void rotatedCube(flecs::world& w, const PrimitiveLibrary& p, bool) {
    renderscenes::place(w, p.plane(), {0, 0, 0}, {6, 1, 6});
    w.entity()
        .set<Transform>({{0, 0.6f, 0}, bx::fromAxisAngle(bx::normalize(bx::Vec3{0.3f, 1, 0.2f}), 0.9f), {0.6f, 0.6f, 0.6f}})
        .set<MeshRenderer>({p.cube(), {}});
    renderscenes::sun(w, 3.0f, true);
}

// Two quads of one mesh, each skinned by its own bone that lifts, moves and
// turns it, on a plane: the skinned programs (vs_skinned.slang, vsSkinned),
// shadow included. Two, so each draw must read its own bones in both passes.
// The mesh is made per renderer (each its own buffers), by makeSkinned below.
MeshHandle g_quad;
SkeletonHandle g_skeleton;
uint32_t g_palette[2] = {SkinnedMesh::kNoSlot, SkinnedMesh::kNoSlot};
void skinnedQuad(flecs::world& w, const PrimitiveLibrary& p, bool) {
    renderscenes::place(w, p.plane(), {0, 0, 0}, {6, 1, 6});
    for (uint32_t slot : g_palette) {
        SkinnedMesh sm;
        sm.skeleton = g_skeleton;
        sm.paletteSlot = slot;
        sm.hasSkinMatrices = true;
        w.entity().set<Transform>(Transform{}).set<MeshRenderer>({g_quad, {}}).set<SkinnedMesh>(sm);
    }
    renderscenes::sun(w, 3.0f, true);
}

#if ENGINE_COMPARE_COOKS
// A pyramid on a plane under the shadow-casting sun, from a cooked file: an
// .obj (its own normals and uvs) through the mesh cooker once, then loaded
// from the .cmesh by each renderer through MeshBinaryLoader, so its buffers
// are that renderer's and its vertex layout is the cooker's.
std::filesystem::path g_cookedPath;
MeshHandle g_cooked;
bool cookPyramid() {
    namespace fs = std::filesystem;
    const fs::path dir = fs::temp_directory_path() / "engine_renderer_compare_test";
    std::error_code ec;
    fs::create_directories(dir, ec);
    std::ofstream(dir / "pyramid.obj")
        << "v -0.5 0 -0.5\nv 0.5 0 -0.5\nv 0.5 0 0.5\nv -0.5 0 0.5\nv 0 0.9 0\n"
           "vt 0 0\nvt 1 0\nvt 1 1\nvt 0 1\nvt 0.5 0.5\n"
           "vn 0 0.486 0.874\nvn 0.874 0.486 0\nvn 0 0.486 -0.874\nvn -0.874 0.486 0\nvn 0 -1 0\n"
           "f 4/4/1 3/3/1 5/5/1\nf 3/3/2 2/2/2 5/5/2\nf 2/2/3 1/1/3 5/5/3\nf 1/1/4 4/4/4 5/5/4\n"
           "f 1/1/5 2/2/5 3/3/5\nf 1/1/5 3/3/5 4/4/5\n";
    assetlib::CookContext ctx;
    ctx.sourcePath = dir / "pyramid.obj";
    ctx.outputPath = dir / "pyramid.cmesh";
    const assetlib::CookResult res = MeshCooker{}.cook(ctx);
    if (!res.success) std::printf("  FAIL  cook pyramid.obj: %s\n", res.error.c_str()), ++g_failures;
    g_cookedPath = ctx.outputPath;
    return res.success;
}
void loadCooked(AssetRegistry& assets, TextureRegistry& textures, MaterialRegistry& materials) {
    AssetStorage storage{assets, textures, materials};
    g_cooked = g_cookedPath.empty() ? MeshHandle{} : MeshBinaryLoader::load(g_cookedPath, "pyramid.obj", storage);
    CHECK(g_cooked.valid(), "the cooked pyramid loads from its file onto this renderer");
}
void cookedPyramid(flecs::world& w, const PrimitiveLibrary& p, bool) {
    renderscenes::place(w, p.plane(), {0, 0, 0}, {6, 1, 6});
    w.entity()
        .set<Transform>({{0, 0, 0}, bx::fromAxisAngle({0, 1, 0}, 0.5f), {1.4f, 1.4f, 1.4f}})
        .set<MeshRenderer>({g_cooked, {}});
    renderscenes::sun(w, 3.0f, true);
}
#else
void loadCooked(AssetRegistry&, TextureRegistry&, MaterialRegistry&) {}
#endif

const renderscenes::Scene kExtra[] = {
    {"rotated_cube", rotatedCube, {3.0f, 2.5f, 4.0f}, {0, 0.4f, 0}},
    {"skinned_quads", skinnedQuad, {1.5f, 2.5f, 4.5f}, {-0.5f, 0.5f, 0}},
#if ENGINE_COMPARE_COOKS
    {"cooked_mesh", cookedPyramid, {2.2f, 2.0f, 3.2f}, {0, 0.5f, 0}},
#endif
};

// The skinned quad's mesh (position, normal, joints, weights; every vertex on
// bone 0) and one bone, through gpu.h: the running renderer's buffers.
void makeSkinned(AssetRegistry& assets, SkeletonRegistry& skeletons) {
    namespace al = assetlib;
    const uint32_t flags = al::VF_POSITION | al::VF_NORMAL | al::VF_JOINTS | al::VF_WEIGHTS;
    const uint32_t stride = al::vertexStride(flags);
    std::vector<uint8_t> bytes(size_t(stride) * 4);
    const float c[4][2] = {{-0.5f, -0.5f}, {0.5f, -0.5f}, {0.5f, 0.5f}, {-0.5f, 0.5f}};
    for (int k = 0; k < 4; ++k) {
        uint8_t* v = bytes.data() + size_t(stride) * k;
        const float pos[3] = {c[k][0], c[k][1], 0}, nrm[3] = {0, 0, 1}, wts[4] = {1, 0, 0, 0};
        const uint8_t joints[4] = {0, 0, 0, 0};
        std::memcpy(v + al::vertexAttributeOffset(flags, al::VF_POSITION), pos, 12);
        std::memcpy(v + al::vertexAttributeOffset(flags, al::VF_NORMAL), nrm, 12);
        std::memcpy(v + al::vertexAttributeOffset(flags, al::VF_JOINTS), joints, 4);
        std::memcpy(v + al::vertexAttributeOffset(flags, al::VF_WEIGHTS), wts, 16);
    }
    const uint16_t idx[6] = {0, 1, 2, 0, 2, 3};
    Mesh quad(gpu::createVertexBuffer(gpu::copy(bytes.data(), uint32_t(bytes.size())), flags),
              gpu::createIndexBuffer(gpu::copy(idx, sizeof idx), gpu::IndexFormat::U16), 6);
    quad.doubleSided = true;
    quad.boundsMin = {-2, -2, -2};
    quad.boundsMax = {2, 2, 2};
    g_quad = assets.addMesh(std::move(quad));
    Skeleton skel;
    skel.bones.resize(1);
    g_skeleton = skeletons.add(std::move(skel));
    // The bones, not the vertices, place them: one up 0.8 and turned 35
    // degrees about Y, the other up 0.5, 1.2 to the left, turned back 50.
    const float turn[2] = {0.61f, -0.87f}, move[2][3] = {{0, 0.8f, 0}, {-1.2f, 0.5f, 0.3f}};
    for (int k = 0; k < 2; ++k) {
        if (g_palette[k] == SkinnedMesh::kNoSlot) g_palette[k] = anim::skinPalettes().acquire(1);
        float rot[16], tr[16];
        bx::mtxRotateY(rot, turn[k]);
        bx::mtxTranslate(tr, move[k][0], move[k][1], move[k][2]);
        bx::mtxMul(anim::skinPalettes().at(g_palette[k]), rot, tr);
    }
}

struct Result {
    std::vector<uint8_t> image;
    uint32_t draws = 0, shadowDraws = 0, items = 0;
    double gpuMs = -1.0;
};

std::vector<renderscenes::Scene> allScenes() {
    std::vector<renderscenes::Scene> s(std::begin(renderscenes::kScenes), std::end(renderscenes::kScenes));
    s.insert(s.end(), std::begin(kExtra), std::end(kExtra));
    return s;
}

void viewOf(const renderscenes::Scene& sc, bool homogeneousDepth, float view[16], float proj[16]) {
    viewmath::lookAt(view, sc.eye, sc.at, {0, 1, 0});
    viewmath::perspective(proj, 50.0f, 1.0f, 0.1f, 50.0f, homogeneousDepth);
}

// Frames until the read back hands one over (at most 16), after `warm` frames.
bool readBack(const std::function<void()>& frame, const std::function<EngResult(uint8_t*, uint64_t*)>& read,
              std::vector<uint8_t>& out) {
    out.assign(size_t(kSize) * kSize * 4, 0);
    for (int i = 0; i < 16; ++i) {
        uint64_t size = out.size();
        const EngResult res = read(out.data(), &size);
        if (res == ENG_OK) return true;
        if (res != ENG_NOT_READY) return false;
        frame();
    }
    return false;
}

// The share of pixels whose worst channel differs past kChannel, and that
// worst; both images written as PPMs when asked or when they fail.
double compareImages(const char* name, const std::vector<uint8_t>& a, const std::vector<uint8_t>& b,
                     bool writeImages, int& worst, const char* nameA = "bgfx", const char* nameB = "wgpu") {
    size_t wrong = 0;
    worst = 0;
    for (size_t p = 0; p + 3 < a.size() && p + 3 < b.size(); p += 4) {
        int m = 0;
        for (int c = 0; c < 3; ++c) m = std::max(m, std::abs(int(a[p + c]) - int(b[p + c])));
        worst = std::max(worst, m);
        if (m > kChannel) ++wrong;
    }
    if (a.size() != b.size() || a.empty()) wrong = size_t(kSize) * kSize;
    const double share = double(wrong) / (double(kSize) * kSize);
    if (writeImages || share > kWrongShare) {
        for (int k = 0; k < 2; ++k) {
            const std::string path = std::string(name) + "." + (k ? nameB : nameA) + ".ppm";
            if (FILE* f = std::fopen(path.c_str(), "wb")) {
                std::fprintf(f, "P6 %d %d 255\n", kSize, kSize);
                const auto& img = k ? b : a;
                for (size_t p = 0; p + 3 < img.size(); p += 4) std::fwrite(&img[p], 1, 3, f);
                std::fclose(f);
            }
        }
    }
    return share;
}

bool runBgfx(std::vector<Result>& results) {
    flecs::world world;
    AssetRegistry assets;
    TextureRegistry textures;
    MaterialRegistry materials;
    SkeletonRegistry skeletons;
    Renderer r;
    r.setOffscreen(true);
    r.setShadowResolution(1024);
    if (!r.init(nullptr, kSize, kSize, world, assets, textures, materials, skeletons)) {
        std::printf("  skip  bgfx: no GPU device here: %s\n", r.initError().c_str());
        return false;
    }
    r.createSceneFB(kSize, kSize);
    bgfx::setDebug(BGFX_DEBUG_PROFILER);   // the GPU timer
    PrimitiveLibrary prims;
    prims.init(assets);
    makeSkinned(assets, skeletons);
    loadCooked(assets, textures, materials);
    const float rowColor[4] = {0.8f, 0.35f, 0.15f, 1.0f};
    renderscenes::g_rowMaterial = materials.addMaterial(Material::standard(rowColor, 0.6f, 0.0f), "cube_row");
    for (const auto& sc : allScenes()) {
        world.delete_with<Transform>();
        sc.build(world, prims, false);
        float view[16], proj[16];
        viewOf(sc, r.homogeneousDepth(), view, proj);
        Result res;
        auto frame = [&] { r.renderScene(view, proj); r.frame(); };
        double gpu = 0;
        int timed = 0;
        for (int i = 0; i < kTimedFrames; ++i) {
            frame();
            const bgfx::Stats* st = bgfx::getStats();
            if (st && st->gpuTimerFreq > 0 && st->gpuTimeEnd > st->gpuTimeBegin) {
                gpu += double(st->gpuTimeEnd - st->gpuTimeBegin) * 1000.0 / double(st->gpuTimerFreq);
                ++timed;
            }
        }
        if (timed) res.gpuMs = gpu / timed;
        if (r.pipeline()) {
            const rdiag::SubmitStats& s = r.pipeline()->submitStats();
            res.draws = s.draws;
            res.shadowDraws = s.shadowDraws;
            res.items = s.itemsConsidered - s.itemsCulled;
        }
        if (!readBack(frame, [&](uint8_t* p, uint64_t* n) { return r.readPixels(DisplayView::Scene, p, n); },
                      res.image))
            std::printf("  FAIL  bgfx: %s did not read back\n", sc.name), ++g_failures;
        results.push_back(std::move(res));
    }
    world.delete_with<Transform>();
    r.shutdown();
    return true;
}

#if ENGINE_COMPARE_LIBRHI
// The first scene again, graded by a 5^3 LUT (wgpu_renderer_test's) and
// crossed by two debug lines, one above the cube and one behind it: what
// librhi's output pass and line pass are held to wgpu's by. Its line count
// is the renderer's; the grade is shown by the image differing from the
// ungraded one.
struct Extra { std::vector<uint8_t> image; uint32_t lineVertices = 0; };
Extra g_extraWgpu, g_extraLibrhi;
template <class R> Extra gradedWithLines(R& r, flecs::world& world, const PrimitiveLibrary& prims) {
    const renderscenes::Scene& sc = renderscenes::kScenes[0];
    world.delete_with<Transform>();
    sc.build(world, prims, false);
    auto lut = std::make_shared<CubeLut>();
    lut->size = 5;
    for (int b = 0; b < 5; ++b)
        for (int g = 0; g < 5; ++g)
            for (int rr = 0; rr < 5; ++rr) lut->rgb.insert(lut->rgb.end(), {rr / 4.0f * 0.5f, g / 4.0f, 1.0f - b / 4.0f});
    DisplayTransform graded;
    graded.lut = lut;
    r.setDisplayTransform(DisplayView::Backbuffer, graded);
    dbg::DebugDraw dd;
    const dbg::Color green{40, 220, 60, 255};
    dd.line({-3, 1.6f, 0}, {3, 1.6f, 0}, green);
    dd.line({-3, 0.0f, -2}, {3, 0.0f, -2}, green);
    r.setDebugDraw(&dd);
    float view[16], proj[16];
    viewOf(sc, r.homogeneousDepth(), view, proj);
    auto frame = [&] { r.renderToBackbuffer(view, proj, kClear, nullptr); r.frame(); };
    Extra e;
    frame();
    if (!readBack(frame, [&](uint8_t* p, uint64_t* n) { return r.readPixels(DisplayView::Scene, p, n); }, e.image))
        std::printf("  FAIL  the graded view did not read back\n"), ++g_failures;
    e.lineVertices = r.forwardStats().debugLineVertices;
    r.setDebugDraw(nullptr);
    r.setDisplayTransform(DisplayView::Backbuffer, DisplayTransform{});
    world.delete_with<Transform>();
    return e;
}
#endif

bool runWgpu(std::vector<Result>& results) {
    flecs::world world;
    AssetRegistry assets;
    TextureRegistry textures;
    MaterialRegistry materials;
    SkeletonRegistry skeletons;
    WgpuRenderer r;
    r.setShadowResolution(1024);
    if (!r.init(nullptr, kSize, kSize, world, assets, textures, materials, skeletons)) {
        std::printf("  skip  wgpu: no adapter here: %s\n", r.initError().c_str());
        return false;
    }
    PrimitiveLibrary prims;
    prims.init(assets);
    makeSkinned(assets, skeletons);
    loadCooked(assets, textures, materials);
    const float rowColor[4] = {0.8f, 0.35f, 0.15f, 1.0f};
    renderscenes::g_rowMaterial = materials.addMaterial(Material::standard(rowColor, 0.6f, 0.0f), "cube_row");
    for (const auto& sc : allScenes()) {
        world.delete_with<Transform>();
        sc.build(world, prims, false);
        float view[16], proj[16];
        viewOf(sc, r.homogeneousDepth(), view, proj);
        Result res;
        auto frame = [&] { r.renderToBackbuffer(view, proj, kClear, nullptr); r.frame(); };
        double gpu = 0;
        int timed = 0;
        for (int i = 0; i < kTimedFrames; ++i) {
            frame();
            if (i > 2 && r.gpuTimeMs() >= 0) { gpu += r.gpuTimeMs(); ++timed; }
        }
        if (timed) res.gpuMs = gpu / timed;
        const wgpufwd::Stats& st = r.forwardStats();
        res.draws = st.drawCalls;
        res.shadowDraws = st.shadowDrawCalls;
        res.items = st.instances;
        if (!readBack(frame, [&](uint8_t* p, uint64_t* n) { return r.readPixels(DisplayView::Scene, p, n); },
                      res.image))
            std::printf("  FAIL  wgpu: %s did not read back\n", sc.name), ++g_failures;
        results.push_back(std::move(res));
    }
#if ENGINE_COMPARE_LIBRHI
    g_extraWgpu = gradedWithLines(r, world, prims);
#endif
    world.delete_with<Transform>();
    const bool clean = r.gpuErrors() == 0;
    r.shutdown();
    CHECK(clean, "wgpu reported no validation error");
    return true;
}

#if ENGINE_COMPARE_LIBRHI
// The librhi renderer, as wgpu's: offscreen, its scene drawn by the forward
// passes (librhi_forward.h), read back through `capture`.
bool runLibrhi(std::vector<Result>& results) {
    flecs::world world;
    AssetRegistry assets;
    TextureRegistry textures;
    MaterialRegistry materials;
    SkeletonRegistry skeletons;
    LibrhiRenderer r;
    r.setShadowResolution(1024);
    if (!r.init(nullptr, kSize, kSize, world, assets, textures, materials, skeletons)) {
        std::printf("  skip  librhi: no device here: %s\n", r.initError().c_str());
        return false;
    }
    PrimitiveLibrary prims;
    prims.init(assets);
    makeSkinned(assets, skeletons);
    loadCooked(assets, textures, materials);
    const float rowColor[4] = {0.8f, 0.35f, 0.15f, 1.0f};
    renderscenes::g_rowMaterial = materials.addMaterial(Material::standard(rowColor, 0.6f, 0.0f), "cube_row");
    for (const auto& sc : allScenes()) {
        world.delete_with<Transform>();
        sc.build(world, prims, false);
        float view[16], proj[16];
        viewOf(sc, r.homogeneousDepth(), view, proj);
        Result res;
        auto frame = [&] { r.renderToBackbuffer(view, proj, kClear, nullptr); r.frame(); };
        double gpu = 0;
        int timed = 0;
        for (int i = 0; i < kTimedFrames; ++i) {
            frame();
            if (i > 2 && r.gpuTimeMs() >= 0) { gpu += r.gpuTimeMs(); ++timed; }
        }
        if (timed) res.gpuMs = gpu / timed;
        const librhifwd::Stats& st = r.forwardStats();
        res.draws = st.drawCalls;
        res.shadowDraws = st.shadowDrawCalls;
        res.items = st.instances;
        if (!readBack(frame, [&](uint8_t* p, uint64_t* n) { return r.readPixels(DisplayView::Scene, p, n); },
                      res.image))
            std::printf("  FAIL  librhi: %s did not read back\n", sc.name), ++g_failures;
        results.push_back(std::move(res));
    }
    g_extraLibrhi = gradedWithLines(r, world, prims);
    world.delete_with<Transform>();
    r.shutdown();
    CHECK(r.gpuErrors() == 0, "librhi reported no validation error, shutdown included");
    return true;
}
#endif

#if ENGINE_WITH_GAME_UI
// ── A game's UI on both (WO-148) ──────────────────────────────────────────────
// The screen UI over a view of an empty world, over a lit scene, and a UI
// panel on a surface in the world, lit. bgfx
// draws the screen UI over its Game View with setScreenUiOnGameView, offscreen,
// and reads that view; wgpu over its offscreen target the same way. The UI is
// libgui's conformance scenes plus a straight-alpha image (createUiImage), so
// shapes, text, lines and images all cross the comparison.

std::vector<uint8_t> g_font;

uint32_t sceneIndex(const char* name) {
    for (uint32_t s = 0; s < libgui_conformance_scene_count(); ++s)
        if (std::strcmp(libgui_conformance_scene_name(s), name) == 0) return s;
    return 0;
}

// A 16x16 disc, white to orange, alpha falling to 0 at the rim: straight alpha.
std::vector<uint8_t> discImage() {
    std::vector<uint8_t> px(16 * 16 * 4);
    for (int y = 0; y < 16; ++y)
        for (int x = 0; x < 16; ++x) {
            const float dx = (x + 0.5f) / 8.0f - 1.0f, dy = (y + 0.5f) / 8.0f - 1.0f;
            const float r = std::sqrt(dx * dx + dy * dy);
            uint8_t* p = &px[size_t(y * 16 + x) * 4];
            p[0] = 255;
            p[1] = uint8_t(255 - 120 * std::min(r, 1.0f));
            p[2] = uint8_t(255 - 230 * std::min(r, 1.0f));
            p[3] = uint8_t(255 * std::max(0.0f, 1.0f - r));
        }
    return px;
}

struct ImagePaint { uint64_t image; };
void paintImage(LibguiPainter* p, LibguiRect r, void* user) {
    const LibguiColor white{1, 1, 1, 1};
    libgui_painter_image_alpha(p, r, static_cast<ImagePaint*>(user)->image, 0, 0, 1, 1, 6.0f, white,
                               LIBGUI_IMAGE_STRAIGHT);
}

// One frame of a Ui: a conformance scene, and the image after it.
void buildUi(LibguiUi* ui, float w, float h, uint32_t scene, ImagePaint* img) {
    libgui_begin_frame(ui, w, h, 1.0f, 1.0f);
    libgui_conformance_build(ui, scene);
    if (img && img->image) {
        LibguiLayout l{};
        l.width = {LIBGUI_SIZE_FIXED, 48.0f};
        l.height = {LIBGUI_SIZE_FIXED, 48.0f};
        LibguiPaintFn fn{paintImage, nullptr, img};
        libgui_add_leaf(ui, libgui_id_from_name("compare image"), l, 0, fn);
    }
    libgui_end_frame(ui);
}

struct UiCase { const char* name; bool world; bool panel; const char* scene; };
const UiCase kUiCases[] = {
    {"ui_empty_world", true, false, "widgets"},
    {"ui_over_scene", true, false, "shapes"},
    {"ui_panel", true, true, "text"},
};

// A plane stood up to face the camera, the panel on it the right way up (as
// ui_panel_render_test places one): the scene for ui_panel.
void panelPlane(flecs::world& w, const PrimitiveLibrary& p, MaterialHandle panel) {
    renderscenes::place(w, p.plane(), {0, 0, 0}, {6, 1, 6});
    w.entity()
        .set<Transform>({{0, 1.0f, 0}, bx::fromAxisAngle({1, 0, 0}, 1.5707963f), {1.6f, 1.0f, 1.6f}})
        .set<MeshRenderer>({p.plane(), panel});
    renderscenes::sun(w, 3.0f, false);
}

struct UiResult { std::vector<uint8_t> image; uint32_t passes = 0, draws = 0; };

// Runs every UI case on `r`, a renderer just made offscreen at kSize. `draw`
// renders the world (or nothing, given no view) for one frame; `read` reads
// the view the screen UI is drawn over.
template <class R>
void runUi(R& r, flecs::world& world, PrimitiveLibrary& prims, const char* who, std::vector<UiResult>& out,
           const std::function<void(R&, const float*, const float*, flecs::world*)>& draw,
           const std::function<EngResult(R&, uint8_t*, uint64_t*)>& read) {
    r.setScreenUiOnGameView(true);
    const std::vector<uint8_t> disc = discImage();
    ImagePaint img{r.createUiImage(16, 16, disc.data())};
    CHECK(img.image != 0, "%s: a UI image is made", who);
    for (const UiCase& c : kUiCases) {
        world.delete_with<Transform>();
        LibguiUi* ui = libgui_ui_new(g_font.data(), g_font.size());
        LibguiUi* panelUi = nullptr;
        bool prepared = true;
        if (c.panel) {
            panelUi = libgui_ui_new(g_font.data(), g_font.size());
            MaterialHandle panelMat;
            panelMat.id = r.prepareUiPanel(panelUi, 128, 128);
            prepared = panelMat.id != 0;
            panelPlane(world, prims, panelMat);
        } else {
            prepared = r.prepareUi(ui);
            if (c.world && std::strcmp(c.scene, "widgets") != 0) renderscenes::litCube(world, prims, false);
        }
        CHECK(prepared, "%s %s: the renderer takes the Ui", who, c.name);
        const renderscenes::Scene& at = renderscenes::kScenes[0];   // lit_cube's view
        float view[16], proj[16];
        if (c.panel) viewmath::lookAt(view, {0, 1.0f, 2.6f}, {0, 1.0f, 0}, {0, 1, 0});
        else viewmath::lookAt(view, at.eye, at.at, {0, 1, 0});
        viewmath::perspective(proj, 50.0f, 1.0f, 0.1f, 50.0f, r.homogeneousDepth());
        const uint32_t scene = sceneIndex(c.scene);
        auto frame = [&] {
            if (c.panel) {
                buildUi(panelUi, 128, 128, scene, nullptr);
                r.submitUi(panelUi);
            } else {
                buildUi(ui, float(kSize), float(kSize), scene, &img);
                r.submitUi(ui);
            }
            draw(r, c.world ? view : nullptr, proj, &world);
            r.frame();
        };
        for (int i = 0; i < 4; ++i) frame();   // layout settles; a panel shows a frame late on bgfx
        UiResult res;
        res.image.assign(size_t(kSize) * kSize * 4, 0);
        bool got = false;
        for (int i = 0; i < 16 && !got; ++i) {
            uint64_t size = res.image.size();
            const EngResult e = read(r, res.image.data(), &size);
            if (e == ENG_OK) got = true;
            else if (e != ENG_NOT_READY) break;
            else frame();
        }
        if (!got) std::printf("  FAIL  %s: %s did not read back\n", who, c.name), ++g_failures;
        if constexpr (!std::is_same_v<R, Renderer>) {
            res.passes = r.uiPassesDrawn();
            res.draws = r.uiDrawsDrawn();
        }
        out.push_back(std::move(res));
        r.releaseUi(ui);
        libgui_ui_free(ui);
        if (panelUi) {
            r.releaseUi(panelUi);
            libgui_ui_free(panelUi);
        }
    }
    world.delete_with<Transform>();
    r.destroyUiImage(img.image);
}

void compareUi(bool writeImages) {
    std::ifstream f(LIBGUI_FONT_PATH, std::ios::binary);
    g_font.assign(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
    CHECK(!g_font.empty(), "libgui's font reads");
    if (g_font.empty()) return;
    std::vector<UiResult> a, b;
    {
        flecs::world world;
        AssetRegistry assets;
        TextureRegistry textures;
        MaterialRegistry materials;
        SkeletonRegistry skeletons;
        Renderer r;
        r.setOffscreen(true);
        r.setShadowResolution(1024);
        if (!r.init(nullptr, kSize, kSize, world, assets, textures, materials, skeletons)) return;
        r.createSceneFB(kSize, kSize);
        PrimitiveLibrary prims;
        prims.init(assets);
        runUi<Renderer>(r, world, prims, "bgfx", a,
            [](Renderer& rr, const float* v, const float* p, flecs::world* w) {
                if (v) rr.renderGameView(v, p, kClear, w);
            },
            [](Renderer& rr, uint8_t* px, uint64_t* n) { return rr.readPixels(DisplayView::Game, px, n); });
        r.shutdown();
    }
    {
        flecs::world world;
        AssetRegistry assets;
        TextureRegistry textures;
        MaterialRegistry materials;
        SkeletonRegistry skeletons;
        WgpuRenderer r;
        r.setShadowResolution(1024);
        if (!r.init(nullptr, kSize, kSize, world, assets, textures, materials, skeletons)) return;
        PrimitiveLibrary prims;
        prims.init(assets);
        runUi<WgpuRenderer>(r, world, prims, "wgpu", b,
            [](WgpuRenderer& rr, const float* v, const float* p, flecs::world* w) {
                if (v) rr.renderToBackbuffer(v, p, kClear, w);
            },
            [](WgpuRenderer& rr, uint8_t* px, uint64_t* n) { return rr.readPixels(DisplayView::Scene, px, n); });
        const bool clean = r.gpuErrors() == 0;
        r.shutdown();
        CHECK(clean, "wgpu reported no validation error through the UI cases");
    }
#if ENGINE_COMPARE_LIBRHI
    std::vector<UiResult> c;
    {
        flecs::world world;
        AssetRegistry assets;
        TextureRegistry textures;
        MaterialRegistry materials;
        SkeletonRegistry skeletons;
        LibrhiRenderer r;
        r.setShadowResolution(1024);
        if (r.init(nullptr, kSize, kSize, world, assets, textures, materials, skeletons)) {
            PrimitiveLibrary prims;
            prims.init(assets);
            runUi<LibrhiRenderer>(r, world, prims, "librhi", c,
                [](LibrhiRenderer& rr, const float* v, const float* p, flecs::world* w) {
                    if (v) rr.renderToBackbuffer(v, p, kClear, w);
                },
                [](LibrhiRenderer& rr, uint8_t* px, uint64_t* n) { return rr.readPixels(DisplayView::Scene, px, n); });
            const bool clean = r.gpuErrors() == 0;
            r.shutdown();
            CHECK(clean, "librhi reported no validation error through the UI cases");
        }
    }
#endif
    std::printf("\n  %-13s %8s %8s   %s\n", "UI", "wrong%", "worst", "wgpu passes / draws");
    for (size_t i = 0; i < std::size(kUiCases) && i < a.size() && i < b.size(); ++i) {
        int worst = 0;
        const double share = compareImages(kUiCases[i].name, a[i].image, b[i].image, writeImages, worst);
        std::printf("  %-13s %7.3f%% %8d   %u / %u\n", kUiCases[i].name, share * 100.0, worst, b[i].passes,
                    b[i].draws);
        CHECK(share <= kWrongShare, "%s: %.3f%% of pixels differ by more than %d (limit %.1f%%)", kUiCases[i].name,
              share * 100.0, kChannel, kWrongShare * 100.0);
        CHECK(b[i].passes == 1 && b[i].draws > 0, "%s: wgpu drew it in one UI pass (%u draws)", kUiCases[i].name,
              b[i].draws);
    }
#if ENGINE_COMPARE_LIBRHI
    // librhi against wgpu, by the same rule.
    std::printf("\n  %-13s %8s %8s   %s\n", "UI librhi", "wrong%", "worst", "librhi passes / draws (wgpu's)");
    for (size_t i = 0; i < std::size(kUiCases) && i < b.size() && i < c.size(); ++i) {
        int worst = 0;
        const double share = compareImages(kUiCases[i].name, b[i].image, c[i].image, writeImages, worst, "wgpu",
                                           "librhi");
        std::printf("  %-13s %7.3f%% %8d   %u / %u (%u)\n", kUiCases[i].name, share * 100.0, worst, c[i].passes,
                    c[i].draws, b[i].draws);
        CHECK(share <= kWrongShare, "%s: librhi against wgpu, %.3f%% of pixels differ by more than %d (limit %.1f%%)",
              kUiCases[i].name, share * 100.0, kChannel, kWrongShare * 100.0);
        CHECK(c[i].passes == 1 && c[i].draws == b[i].draws, "%s: librhi drew it in one UI pass, as many draws as wgpu "
              "(%u, %u)", kUiCases[i].name, c[i].draws, b[i].draws);
    }
    CHECK(c.size() == std::size(kUiCases), "librhi ran every UI case (%zu)", c.size());
#endif
}
#endif  // ENGINE_WITH_GAME_UI

}  // namespace

int main(int argc, char** argv) {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    const bool writeImages = argc > 1 && std::strcmp(argv[1], "--images") == 0;
    std::printf("renderer_compare_test: bgfx and wgpu, the same scenes at %dx%d\n", kSize, kSize);
    std::vector<Result> bgfxR, wgpuR;
#if ENGINE_COMPARE_COOKS
    cookPyramid();
#endif
    if (!runBgfx(bgfxR)) return kSkip;
    if (!runWgpu(wgpuR)) return kSkip;
    const auto scenes = allScenes();

    std::printf("\n  %-13s %8s %8s   %6s %6s   %6s %6s   %6s %6s   %9s %9s\n", "scene", "wrong%", "worst",
                "draws", "", "shadow", "", "items", "", "gpu ms", "");
    std::printf("  %-13s %8s %8s   %6s %6s   %6s %6s   %6s %6s   %9s %9s\n", "", "", "", "bgfx", "wgpu", "bgfx",
                "wgpu", "bgfx", "wgpu", "bgfx", "wgpu");
    for (size_t i = 0; i < scenes.size() && i < bgfxR.size() && i < wgpuR.size(); ++i) {
        int worst = 0;
        const double share = compareImages(scenes[i].name, bgfxR[i].image, wgpuR[i].image, writeImages, worst);
        std::printf("  %-13s %7.3f%% %8d   %6u %6u   %6u %6u   %6u %6u   %9.3f %9.3f\n", scenes[i].name,
                    share * 100.0, worst, bgfxR[i].draws, wgpuR[i].draws, bgfxR[i].shadowDraws,
                    wgpuR[i].shadowDraws, bgfxR[i].items, wgpuR[i].items, bgfxR[i].gpuMs, wgpuR[i].gpuMs);
        CHECK(share <= kWrongShare, "%s: %.3f%% of pixels differ by more than %d (limit %.1f%%)", scenes[i].name,
              share * 100.0, kChannel, kWrongShare * 100.0);
        CHECK(bgfxR[i].items == wgpuR[i].items, "%s: both drew the same items (%u)", scenes[i].name,
              bgfxR[i].items);
    }
#if ENGINE_COMPARE_LIBRHI
    // librhi against wgpu, scene by scene, by the same rule; its counters and
    // GPU time beside wgpu's and bgfx's.
    std::vector<Result> rhiR;
    if (runLibrhi(rhiR)) {
        std::printf("\n  %-13s %8s %8s   %6s %6s %6s   %6s %6s %6s   %9s %9s %9s\n", "librhi", "wrong%", "worst",
                    "draws", "", "", "shadow", "", "", "gpu ms", "", "");
        std::printf("  %-13s %8s %8s   %6s %6s %6s   %6s %6s %6s   %9s %9s %9s\n", "vs wgpu", "", "", "bgfx", "wgpu",
                    "librhi", "bgfx", "wgpu", "librhi", "bgfx", "wgpu", "librhi");
        for (size_t i = 0; i < scenes.size() && i < rhiR.size() && i < wgpuR.size() && i < bgfxR.size(); ++i) {
            int worst = 0;
            const double share = compareImages(scenes[i].name, wgpuR[i].image, rhiR[i].image, writeImages, worst,
                                               "wgpu", "librhi");
            std::printf("  %-13s %7.3f%% %8d   %6u %6u %6u   %6u %6u %6u   %9.3f %9.3f %9.3f\n", scenes[i].name,
                        share * 100.0, worst, bgfxR[i].draws, wgpuR[i].draws, rhiR[i].draws, bgfxR[i].shadowDraws,
                        wgpuR[i].shadowDraws, rhiR[i].shadowDraws, bgfxR[i].gpuMs, wgpuR[i].gpuMs, rhiR[i].gpuMs);
            CHECK(share <= kWrongShare, "%s: librhi against wgpu, %.3f%% of pixels differ by more than %d (limit %.1f%%)",
                  scenes[i].name, share * 100.0, kChannel, kWrongShare * 100.0);
            CHECK(rhiR[i].items == wgpuR[i].items && rhiR[i].draws == wgpuR[i].draws
                      && rhiR[i].shadowDraws == wgpuR[i].shadowDraws,
                  "%s: librhi drew wgpu's items, draws and shadow draws (%u, %u, %u)", scenes[i].name,
                  rhiR[i].items, rhiR[i].draws, rhiR[i].shadowDraws);
        }
        int worst = 0, gradeWorst = 0;
        const double share = compareImages("graded_lines", g_extraWgpu.image, g_extraLibrhi.image, writeImages, worst,
                                           "wgpu", "librhi");
        const double graded = compareImages("graded_vs_plain", rhiR[0].image, g_extraLibrhi.image, false, gradeWorst,
                                            "plain", "graded");
        std::printf("  %-13s %7.3f%% %8d   lines %u / %u\n", "graded_lines", share * 100.0, worst,
                    g_extraWgpu.lineVertices, g_extraLibrhi.lineVertices);
        // A line is a pixel thick: no share of the image would see one drawn
        // wrongly, so this view is held to the worst pixel as well.
        CHECK(share <= kWrongShare && worst <= kChannel, "graded_lines: the LUT and the debug lines, librhi against "
              "wgpu, %.3f%% differ by more than %d, the worst by %d", share * 100.0, kChannel, worst);
        CHECK(graded > 0.5, "the grade is applied: %.1f%% of librhi's pixels differ from the ungraded scene",
              graded * 100.0);
        CHECK(g_extraLibrhi.lineVertices == 4 && g_extraWgpu.lineVertices == 4,
              "both drew the two debug lines' 4 vertices (%u, %u)", g_extraWgpu.lineVertices,
              g_extraLibrhi.lineVertices);
    }
#endif
#if ENGINE_WITH_GAME_UI
    compareUi(writeImages);
#endif
    for (uint32_t slot : g_palette)
        if (slot != SkinnedMesh::kNoSlot) anim::skinPalettes().release(slot);
    if (g_failures) { std::printf("%d FAILURE(S)\n", g_failures); return 1; }
    std::printf("PASS\n");
    return 0;
}
