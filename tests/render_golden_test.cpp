// render_golden_test — the bgfx renderer's pixels, read back through the
// contract's `capture` shape (Renderer::readPixels) and compared with committed
// images (WO-098). The proof WO-099 needs that moving the renderer behind
// EngRendererProvider changed nothing.
//
//   render_golden_test                 compare every scene with its golden
//   render_golden_test --record        write the goldens (into the source tree)
//   render_golden_test --break <what>  a deliberate break that MUST fail the
//                                      comparison and leave its images behind:
//                                      tonemap (no tone mapper) or light (the
//                                      key light dropped)
//
// No GPU, no device: the test says so by name and exits 77, which ctest
// reports as skipped (SKIP_RETURN_CODE), never as passed.
//
// TOLERANCE. A pixel is wrong when any channel is more than kChannel away from
// the golden; a scene fails when more than kWrongShare of its pixels are wrong.
// The goldens are recorded on one backend; another backend's rasteriser and
// shadow filtering differ at edges, so it gets kOtherBackendShare, stated here
// rather than tuned silently. Both numbers are in src/render/info.md.
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <string>
#include <vector>

#include <flecs.h>
#define STB_IMAGE_IMPLEMENTATION   // static: the test's own copy, no symbol shared
#define STB_IMAGE_STATIC
#define STBI_ONLY_PNG
#include <stb_image.h>
#define STB_IMAGE_WRITE_IMPLEMENTATION
#define STB_IMAGE_WRITE_STATIC
#include <stb_image_write.h>

#include "animation/skeleton_registry.h"
#include "components/light.h"
#include "components/mesh_renderer.h"
#include "core/transform.h"
#include "render/asset_registry.h"
#include "render/material_registry.h"
#include "render/primitive_library.h"
#include "render/renderer.h"
#include "render/texture_registry.h"
#include "render/view_math.h"

namespace {

constexpr int      kSize = 256;                  // every scene, square
constexpr int      kChannel = 6;                 // per channel, of 255
constexpr double   kWrongShare = 0.002;          // the recording backend
constexpr double   kOtherBackendShare = 0.02;    // any other backend
constexpr const char* kRecordedOn = "metal";     // the backend the goldens came from
constexpr int      kSkip = 77;

int g_failures = 0;
#define CHECK(c, ...) do { if (!(c)) { std::printf("  FAIL  " __VA_ARGS__); std::printf("\n"); ++g_failures; } \
                           else { std::printf("  ok    " __VA_ARGS__); std::printf("\n"); } } while (0)

struct Scene {
    const char* name;
    void (*build)(flecs::world&, const PrimitiveLibrary&, bool dropKeyLight);
    bx::Vec3 eye, at;
};

// Radians, as a camera turns: pitch (negative is down), then yaw about world Y
// (0 faces -Z, +pi/2 faces -X). A light shines along its local -Z.
bx::Quaternion aim(float pitch, float yaw) {
    return bx::mul(bx::fromAxisAngle({0, 1, 0}, yaw), bx::fromAxisAngle({1, 0, 0}, pitch));
}

void place(flecs::world& w, MeshHandle mesh, bx::Vec3 pos, bx::Vec3 scale = {1, 1, 1}) {
    Transform t;
    t.position = pos;
    t.scale = scale;
    w.entity().set<Transform>(t).set<MeshRenderer>({mesh, {}});
}

void sun(flecs::world& w, float intensity, bool shadows) {
    Transform t;
    t.rotation = aim(-0.7f, 2.31f);   // down, from behind the cube and to the right: its shadow falls toward the camera's left
    Light l;
    l.type = LightType::Directional;
    l.intensity = intensity;
    l.castShadows = shadows;
    w.entity().set<Transform>(t).set<Light>(l);
}

// A cube on a plane, one shadow-casting sun.
void litCube(flecs::world& w, const PrimitiveLibrary& p, bool drop) {
    place(w, p.plane(), {0, 0, 0}, {6, 1, 6});
    place(w, p.cube(), {0, 0.5f, 0});
    if (!drop) sun(w, 3.0f, true);
}

// Cube, sphere and plane under a warm point light and a dim sun.
void threeShapes(flecs::world& w, const PrimitiveLibrary& p, bool drop) {
    place(w, p.plane(), {0, 0, 0}, {8, 1, 8});
    place(w, p.cube(), {-1.2f, 0.5f, 0});
    place(w, p.sphere(), {1.2f, 0.5f, 0});
    Transform t;
    t.position = {0, 2.0f, 1.5f};
    Light l;
    l.type = LightType::Point;
    l.intensity = 8.0f;
    l.range = 8.0f;
    l.useTemperature = true;
    l.temperatureK = 2700.0f;
    if (!drop) w.entity().set<Transform>(t).set<Light>(l);
    sun(w, 0.4f, false);
}

// A sphere under a spot light, the rest dark: falloff and the cone's edge.
void spotSphere(flecs::world& w, const PrimitiveLibrary& p, bool drop) {
    place(w, p.plane(), {0, 0, 0}, {6, 1, 6});
    place(w, p.sphere(), {0, 0.5f, 0});
    Transform t;
    t.position = {0, 3.0f, 0};
    t.rotation = aim(-1.5707963f, 0.0f);   // straight down
    Light l;
    l.type = LightType::Spot;
    l.intensity = 12.0f;
    l.range = 10.0f;
    l.spotInner = 20.0f;
    l.spotOuter = 30.0f;
    if (!drop) w.entity().set<Transform>(t).set<Light>(l);
}

// Five cubes sharing a mesh and a material made in code (as engCreateMaterial
// makes one), and one sphere: the cubes are one instanced run. The material's
// program replaced the instanced one, so the run drew its first cube alone
// (BUG-0256).
MaterialHandle g_rowMaterial;
void cubeRow(flecs::world& w, const PrimitiveLibrary& p, bool drop) {
    place(w, p.plane(), {0, 0, 0}, {8, 1, 8});
    for (int i = 0; i < 5; ++i)   // the cube is 2 across: 0.8 wide, 0.4 apart
        w.entity()
            .set<Transform>({{-2.4f + 1.2f * (float)i, 0.4f, -0.6f}, {0, 0, 0, 1}, {0.4f, 0.4f, 0.4f}})
            .set<MeshRenderer>({p.cube(), g_rowMaterial});
    place(w, p.sphere(), {0, 0.35f, 1.0f}, {0.7f, 0.7f, 0.7f});
    if (!drop) sun(w, 3.0f, true);
}

const Scene kScenes[] = {
    {"lit_cube",     litCube,     {3.0f, 2.5f, 4.0f}, {0, 0.4f, 0}},
    {"three_shapes", threeShapes, {0.0f, 2.5f, 5.0f}, {0, 0.4f, 0}},
    {"spot_sphere",  spotSphere,  {2.5f, 3.0f, 3.5f}, {0, 0.3f, 0}},
    {"cube_row",     cubeRow,     {1.5f, 3.5f, 5.5f}, {0, 0.2f, 0}},
};

// Draws the scene until the read back hands over a frame. Three frames first,
// so nothing drawn on a first frame only (a cache, a shadow map) is captured.
bool capture(Renderer& r, const float view[16], const float proj[16], std::vector<uint8_t>& out) {
    out.assign((size_t)kSize * kSize * 4, 0);
    for (int i = 0; i < 3; ++i) { r.renderScene(view, proj); r.frame(); }
    for (int i = 0; i < 16; ++i) {
        uint64_t size = out.size();
        const EngResult res = r.readPixels(DisplayView::Scene, out.data(), &size);
        if (res == ENG_OK) return true;
        if (res != ENG_NOT_READY) { std::printf("  FAIL  readPixels returned %d\n", res); return false; }
        r.renderScene(view, proj);
        r.frame();
    }
    std::printf("  FAIL  readPixels still not ready after 16 frames\n");
    return false;
}

struct Diff { size_t wrong = 0; int worst = 0; int wx = 0, wy = 0; std::vector<uint8_t> image; };

Diff compare(const std::vector<uint8_t>& got, const uint8_t* want) {
    Diff d;
    d.image.assign(got.size(), 255);
    for (int y = 0; y < kSize; ++y)
        for (int x = 0; x < kSize; ++x) {
            const size_t i = ((size_t)y * kSize + x) * 4;
            int m = 0;
            for (int c = 0; c < 4; ++c) m = std::max(m, std::abs((int)got[i + c] - (int)want[i + c]));
            for (int c = 0; c < 3; ++c)   // the difference, x8 so a small one shows
                d.image[i + c] = (uint8_t)std::min(255, 8 * std::abs((int)got[i + c] - (int)want[i + c]));
            if (m > kChannel) ++d.wrong;
            if (m > d.worst) { d.worst = m; d.wx = x; d.wy = y; }
        }
    return d;
}

bool writePng(const std::string& path, const std::vector<uint8_t>& rgba) {
    return stbi_write_png(path.c_str(), kSize, kSize, 4, rgba.data(), kSize * 4) != 0;
}

}  // namespace

int main(int argc, char** argv) {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    const bool record = argc > 1 && std::strcmp(argv[1], "--record") == 0;
    const char* brk = argc > 2 && std::strcmp(argv[1], "--break") == 0 ? argv[2] : nullptr;
    if (argc > 1 && !record && !brk) {
        std::printf("usage: render_golden_test [--record | --break tonemap|light]\n");
        return 2;
    }
    const bool breakTonemap = brk && std::strcmp(brk, "tonemap") == 0;
    const bool breakLight   = brk && std::strcmp(brk, "light") == 0;
    if (brk && !breakTonemap && !breakLight) { std::printf("unknown break '%s'\n", brk); return 2; }
    std::printf("render_golden_test%s%s\n", record ? " --record" : "", brk ? " --break " : "");

    flecs::world world;
    AssetRegistry assets;
    TextureRegistry textures;
    MaterialRegistry materials;
    SkeletonRegistry skeletons;
    Renderer r;
    r.setOffscreen(true);
    r.setShadowResolution(1024);
    if (!r.init(nullptr, kSize, kSize, world, assets, textures, materials, skeletons)) {
        std::printf("  skip  no GPU device here: %s\n", r.initError().c_str());
        return kSkip;
    }
    const std::string backend = r.backendName();
    std::printf("backend: %s (goldens recorded on %s)\n", backend.c_str(), kRecordedOn);
    r.createSceneFB(kSize, kSize);
    PrimitiveLibrary prims;
    prims.init(assets);
    const float rowColor[4] = {0.8f, 0.35f, 0.15f, 1.0f};
    g_rowMaterial = materials.addMaterial(Material::standard(rowColor, 0.6f, 0.0f), "cube_row");

    // ── The capture part's contract, before any frame ───────────────────────
    {
        uint64_t size = 0;
        CHECK(r.readPixels(DisplayView::Scene, nullptr, &size) == ENG_ERROR_BUFFER_TOO_SMALL
                  && size == (uint64_t)kSize * kSize * 4,
              "a short buffer is ENG_ERROR_BUFFER_TOO_SMALL with the size needed (%llu)",
              (unsigned long long)size);
        std::vector<uint8_t> buf(size);
        CHECK(r.readPixels(DisplayView::Scene, buf.data(), &size) == ENG_NOT_READY,
              "nothing presented yet: ENG_NOT_READY");
        CHECK(r.readPixels(DisplayView::Backbuffer, buf.data(), &size) == ENG_ERROR_UNSUPPORTED,
              "the backbuffer is not a view it can copy: ENG_ERROR_UNSUPPORTED");
        CHECK(r.readPixels(DisplayView::Scene, buf.data(), nullptr) == ENG_ERROR_INVALID_ARGUMENT,
              "no size: ENG_ERROR_INVALID_ARGUMENT");
    }

    if (breakTonemap) {
        DisplayTransform t;
        t.toneMapper = display::ToneMapper::None;
        r.setDisplayTransform(DisplayView::Scene, t);
    }

    const double share = backend == kRecordedOn ? kWrongShare : kOtherBackendShare;
    int brokeScenes = 0;
    std::vector<uint8_t> previous;
    for (const Scene& sc : kScenes) {
        world.delete_with<Transform>();
        sc.build(world, prims, breakLight);
        float view[16], proj[16];
        viewmath::lookAt(view, sc.eye, sc.at, {0, 1, 0});
        viewmath::perspective(proj, 50.0f, 1.0f, 0.1f, 50.0f, r.homogeneousDepth());

        std::vector<uint8_t> got;
        if (!capture(r, view, proj, got)) { ++g_failures; continue; }
        if (!previous.empty() && got == previous)
            std::printf("  FAIL  %s is the previous scene's picture: the read back is stale\n", sc.name), ++g_failures;
        previous = got;

        const std::string golden = std::string(GOLDEN_DIR) + "/" + sc.name + ".png";
        if (record) {
            CHECK(writePng(golden, got), "recorded %s", golden.c_str());
            continue;
        }
        int w = 0, h = 0, n = 0;
        uint8_t* want = stbi_load(golden.c_str(), &w, &h, &n, 4);
        if (!want || w != kSize || h != kSize) {
            std::printf("  FAIL  %s: no %dx%d golden at %s\n", sc.name, kSize, kSize, golden.c_str());
            if (want) stbi_image_free(want);
            ++g_failures;
            continue;
        }
        const Diff d = compare(got, want);
        stbi_image_free(want);
        const double wrongShare = (double)d.wrong / ((double)kSize * kSize);
        const bool ok = wrongShare <= share;
        if (!ok) {
            // Beside the test's output (ctest runs it in the build directory).
            const std::string gotPath = std::string(sc.name) + ".got.png";
            const std::string diffPath = std::string(sc.name) + ".diff.png";
            const bool wrote = writePng(gotPath, got) && writePng(diffPath, d.image);
            std::printf("        wrote %s and %s%s\n", gotPath.c_str(), diffPath.c_str(), wrote ? "" : " (FAILED)");
            if (brk && wrote) ++brokeScenes;
        }
        if (brk) {
            std::printf("  %s  %-13s %.2f%% wrong under the break (worst %d at %d,%d)\n",
                        ok ? "note" : "ok  ", sc.name, wrongShare * 100.0, d.worst, d.wx, d.wy);
        } else {
            CHECK(ok, "%-13s %.3f%% of pixels off by more than %d (limit %.1f%%), worst %d at (%d,%d)",
                  sc.name, wrongShare * 100.0, kChannel, share * 100.0, d.worst, d.wx, d.wy);
        }
    }
    if (brk) CHECK(brokeScenes > 0, "the break '%s' failed the comparison in %d scene(s), images written",
                   brk, brokeScenes);

    // ── The last parentless mesh deleted, a parented one left ───────────────
    // The cull streams were sized only when parentless items existed, so once the
    // last of them went the streams kept the previous view's length and the
    // children appended after it: an assert in debug, and in release a child
    // culled with the deleted object's bounds (BUG-0273). Here that object is
    // behind the camera, so the stale bounds drop the child from the picture.
    if (!record && !brk) {
        std::printf("\n-- the last parentless mesh deleted, a child left --\n");
        world.delete_with<Transform>();
        float view[16], proj[16];
        viewmath::lookAt(view, {0.0f, 2.0f, 4.0f}, {0, 0.5f, 0}, {0, 1, 0});
        viewmath::perspective(proj, 50.0f, 1.0f, 0.1f, 50.0f, r.homogeneousDepth());
        auto childScene = [&] {
            flecs::entity holder = world.entity().set<Transform>(Transform{});
            world.entity().child_of(holder)
                .set<Transform>({{0, 0.5f, 0}, {0, 0, 0, 1}, {1, 1, 1}})
                .set<MeshRenderer>({prims.cube(), {}});
            sun(world, 3.0f, false);
        };
        childScene();
        std::vector<uint8_t> alone, after;
        const bool a = capture(r, view, proj, alone);
        flecs::entity behind = world.entity()
            .set<Transform>({{0, 0.5f, 30.0f}, {0, 0, 0, 1}, {1, 1, 1}})
            .set<MeshRenderer>({prims.cube(), {}});
        std::vector<uint8_t> with;
        const bool b = capture(r, view, proj, with);
        behind.destruct();
        const bool c = capture(r, view, proj, after);
        CHECK(a && b && c && (double)compare(after, alone.data()).wrong <= share * kSize * kSize
                  && (double)compare(with, alone.data()).wrong <= share * kSize * kSize,
              "the child draws the same before, with and after the parentless cube");
    }

    // ── A rotated mesh is lit by its own normals ────────────────────────────
    // A cube turned 40 degrees about Y, a sun shining along -X. Its local +Z
    // face (world normal (0.64, 0, 0.77)) faces the light and the camera: lit.
    // Its local -X face, also seen, faces away: ambient alone. The normal
    // matrix was built from `model[k].xyz`, which on every backend but OpenGL
    // is a ROW (bgfx_shader.sh): the transposed rotation, -40 degrees, which
    // turned the lit face away and left both faces dark (BUG-0276). None of
    // the scenes above rotates a mesh, and an unrotated matrix is its own
    // transpose, so their goldens never saw it.
    if (!record && !brk) {
        std::printf("\n-- a rotated mesh is lit by its own normals --\n");
        world.delete_with<Transform>();
        const float turn = 40.0f * 3.14159265f / 180.0f;
        world.entity()
            .set<Transform>({{0, 0.5f, 0}, bx::fromAxisAngle({0, 1, 0}, turn), {0.5f, 0.5f, 0.5f}})
            .set<MeshRenderer>({prims.cube(), {}});
        Transform st;
        st.rotation = aim(0.0f, 1.5707963f);   // shines along -X: toward the light is +X
        Light sunL;
        sunL.intensity = 3.0f;
        world.entity().set<Transform>(st).set<Light>(sunL);
        float view[16], proj[16];
        viewmath::lookAt(view, {0.0f, 0.5f, 4.0f}, {0, 0.5f, 0}, {0, 1, 0});
        viewmath::perspective(proj, 50.0f, 1.0f, 0.1f, 50.0f, r.homogeneousDepth());
        std::vector<uint8_t> got;
        if (capture(r, view, proj, got)) {
            // The faces' centres, projected: x = 0.32 and -0.385 at ~3.6 m.
            auto lum = [&](int x, int y) {
                const uint8_t* p = got.data() + ((size_t)y * kSize + x) * 4;
                return (int)p[0] + p[1] + p[2];
            };
            const int lit = lum(kSize / 2 + kSize * 19 / 200, kSize / 2);
            const int away = lum(kSize / 2 - kSize * 22 / 200, kSize / 2);
            CHECK(lit > away + 150, "the face turned toward the sun is lit (%d), the one turned away is not (%d)",
                  lit, away);
        }
        // Two of them, one mesh and material: one instanced run, whose matrix
        // comes from instance data (vs_instanced.sc), not u_model. The second
        // cube is below the frame's centre line, the same face read there.
        world.entity()
            .set<Transform>({{0, -0.6f, 0}, bx::fromAxisAngle({0, 1, 0}, turn), {0.5f, 0.5f, 0.5f}})
            .set<MeshRenderer>({prims.cube(), {}});
        world.entity()
            .set<Transform>({{0, 1.6f, 0}, bx::fromAxisAngle({0, 1, 0}, turn), {0.5f, 0.5f, 0.5f}})
            .set<MeshRenderer>({prims.cube(), {}});
        if (capture(r, view, proj, got)) {
            auto lum = [&](int x, int y) {
                const uint8_t* p = got.data() + ((size_t)y * kSize + x) * 4;
                return (int)p[0] + p[1] + p[2];
            };
            const int lit = lum(kSize / 2 + kSize * 19 / 200, kSize / 2);
            const int away = lum(kSize / 2 - kSize * 22 / 200, kSize / 2);
            const uint32_t runs = r.pipeline() ? r.pipeline()->submitStats().instancedDraws : 0;
            CHECK(runs >= 1 && lit > away + 150,
                  "drawn instanced (%u instanced draw(s)), the face toward the sun is lit (%d against %d)",
                  runs, lit, away);
        }
        world.delete_with<Transform>();
    }

    world.delete_with<Transform>();
    r.shutdown();
    if (g_failures) { std::printf("%d FAILURE(S)\n", g_failures); return 1; }
    std::printf("PASS\n");
    return 0;
}
