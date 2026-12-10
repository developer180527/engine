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
//   render_golden_test --contract      the same scenes in an engine's world,
//                                      drawn by forward-bgfx behind
//                                      EngRendererProvider through the
//                                      engine's RendererDriver (WO-099's
//                                      "same pixels"), held to the same goldens;
//                                      then a scene seen through a camera entity
//                                      (the view the engine builds, its clear
//                                      colour decoded), and into an editor
//                                      viewport, held to the golden too
//
// No GPU, no device: the test says so by name and exits 77, which ctest
// reports as skipped (SKIP_RETURN_CODE), never as passed.
//
// TOLERANCE. A pixel is wrong when any channel is more than kChannel away from
// the golden; a scene fails when more than kWrongShare of its pixels are wrong.
// The goldens are recorded on one backend; another backend's rasteriser and
// shadow filtering differ at edges, so it gets kOtherBackendShare, stated here
// rather than tuned silently. Both numbers are in src/render/info.md.
#include <algorithm>
#include <cctype>
#include <cmath>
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
#include "components/camera.h"
#include "components/light.h"
#include "components/mesh_renderer.h"
#include "core/colour.h"
#include "core/display_transform.h"
#include "core/transform.h"
#include "render/asset_registry.h"
#include "render/material_registry.h"
#include "render/primitive_library.h"
#include "render/renderer.h"
#include "render/texture_registry.h"
#include "render/view_math.h"
#include "render_scenes.h"

#include "capi/eng_internal.h"
#include "render/bgfx_renderer_provider.h"
#include "runtime/camera_util.h"
#include "runtime/renderer_driver.h"
#include "runtime/renderer_host.h"
#include "runtime/runtime.h"
#include <bgfx/bgfx.h>
#include <eng/eng_engine.h>
#include <eng/eng_world.h>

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

using namespace renderscenes;   // the scenes, render_scenes.h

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

// One scene's picture through the contract: frames until `capture` hands one
// over, three first as capture() above does.
bool captureContract(RendererDriver& driver, const EngRenderView& v, uint64_t& index, std::vector<uint8_t>& out) {
    auto* cap = static_cast<const EngRendererCapture*>(driver.part(ENG_RENDERER_CAPTURE, 1));
    if (!cap) { std::printf("  FAIL  forward-bgfx has no capture part\n"); return false; }
    out.assign((size_t)kSize * kSize * 4, 0);
    std::string why;
    for (int i = 0; i < 20; ++i) {
        RendererDriver::Frame f;
        f.index = ++index;
        bool presented = false;
        if (driver.frame(&v, 1, f, presented, why) != ENG_OK) {
            std::printf("  FAIL  a frame was refused: %s\n", why.c_str());
            return false;
        }
        uint64_t size = out.size();
        if (i >= 3 && cap->read_pixels(driver.self(), v.surface, out.data(), &size) == ENG_OK) return true;
    }
    std::printf("  FAIL  capture still not ready after 20 frames\n");
    return false;
}

// --contract: an engine's world, its host, RendererDriver and forward-bgfx.
int contractMain() {
    std::printf("render_golden_test --contract\n");
    EngEngineDesc ed = ENG_INIT(EngEngineDesc);
    ed.api_version = ENG_API_VERSION;
    EngEngine* engine = nullptr;
    EngWorld* cworld = nullptr;
    if (engCreateEngine(&ed, &engine) != ENG_OK || engCreateWorld(engine, nullptr, &cworld) != ENG_OK) {
        std::printf("  FAIL  no headless engine: %s\n", engGetLastErrorMessage());
        return 1;
    }
    EngineRuntime* rt = engInternalRuntime(engine);
    int result = 0;
    {
        RendererHost host(RendererHost::sourcesOf(*rt));
        RendererDriver driver;
        std::string why;
        if (!driver.create(engRendererForwardBgfxProvider(), cworld, host, "{\"shadow_resolution\": 1024}", why)) {
            std::printf("  skip  no GPU device here: %s\n", why.c_str());
            result = kSkip;
        } else {
            rt->assetService().setUploads(false);
            std::string backend = bgfx::getRendererName(bgfx::getRendererType());   // "Metal"
            for (char& ch : backend) ch = (char)std::tolower((unsigned char)ch);
            std::printf("backend: %s (goldens recorded on %s)\n", backend.c_str(), kRecordedOn);
            const double share = backend == kRecordedOn ? kWrongShare : kOtherBackendShare;
            const EngSurface surface = driver.createOffscreen(kSize, kSize, why);
            CHECK(surface != 0, "a %dx%d offscreen surface%s%s", kSize, kSize, surface ? "" : ": ", why.c_str());
            flecs::world& world = rt->simWorld();
            const float rowColor[4] = {0.8f, 0.35f, 0.15f, 1.0f};
            g_rowMaterial = rt->ctx().materials.addMaterial(Material::standard(rowColor, 0.6f, 0.0f), "cube_row");
            uint64_t index = 0;
            // A picture held to a scene's golden; on failure, both written beside the test.
            auto held = [&](const char* label, const char* scene, const std::vector<uint8_t>& got) {
                const std::string golden = std::string(GOLDEN_DIR) + "/" + scene + ".png";
                int w = 0, h = 0, n = 0;
                uint8_t* want = stbi_load(golden.c_str(), &w, &h, &n, 4);
                if (!want || w != kSize || h != kSize) {
                    std::printf("  FAIL  %s: no %dx%d golden at %s\n", label, kSize, kSize, golden.c_str());
                    if (want) stbi_image_free(want);
                    ++g_failures;
                    return;
                }
                const Diff df = compare(got, want);
                stbi_image_free(want);
                const double wrongShare = (double)df.wrong / ((double)kSize * kSize);
                if (wrongShare > share) {
                    const std::string gotPath = std::string(label) + ".contract.got.png";
                    const std::string diffPath = std::string(label) + ".contract.diff.png";
                    writePng(gotPath, got);
                    writePng(diffPath, df.image);
                    std::printf("        wrote %s and %s\n", gotPath.c_str(), diffPath.c_str());
                }
                CHECK(wrongShare <= share, "%-13s %.3f%% of pixels off by more than %d (limit %.1f%%), worst %d at (%d,%d)",
                      label, wrongShare * 100.0, kChannel, share * 100.0, df.worst, df.wx, df.wy);
            };
            std::vector<uint8_t> previous;
            for (const Scene& sc : kScenes) {
                if (!surface) break;
                world.delete_with<Transform>();
                sc.build(world, rt->primitives(), false);
                EngRenderView v{};
                v.surface = surface;
                v.flags = ENG_VIEW_F_CLEAR;
                viewmath::lookAt(v.view, sc.eye, sc.at, {0, 1, 0});
                v.projection = ENG_PROJECTION_PERSPECTIVE;
                v.fov_y_degrees = 50.0f;
                v.near_plane = 0.1f;
                v.far_plane = 50.0f;
                v.clear_color[3] = 1.0f;   // black, as the goldens were cleared
                const DisplayTransform d;   // what the IRenderer goldens used: the defaults
                v.exposure = d.exposure;
                v.tone_mapper = ENG_TONE_MAPPER_PBR_NEUTRAL;
                std::vector<uint8_t> got;
                if (!captureContract(driver, v, index, got)) { ++g_failures; continue; }
                if (!previous.empty() && got == previous)
                    std::printf("  FAIL  %s is the previous scene's picture\n", sc.name), ++g_failures;
                previous = got;
                held(sc.name, sc.name, got);
            }

            // Through a camera entity: the view the engine builds for a game
            // (RendererDriver::primaryView), not one written here. Its clear
            // colour is sRGB-encoded and decoded on the way; written as it
            // was, 0.5 grey read back as about 188 (BUG-0300).
            const Scene& sc = kScenes[0];
            auto cameraAt = [&](const float clear[4]) {
                const bx::Vec3 dir = bx::sub(sc.at, sc.eye);
                Transform t{};
                t.position = sc.eye;
                t.rotation = aim(std::atan2(dir.y, std::sqrt(dir.x * dir.x + dir.z * dir.z)), std::atan2(-dir.x, -dir.z));
                Camera c{};
                c.fov = 50.0f;
                c.nearPlane = 0.1f;
                c.farPlane = 50.0f;
                std::copy(clear, clear + 4, c.clearColor);
                world.entity().set<Transform>(t).set<Camera>(c);
            };
            auto throughCamera = [&](EngSurface target, std::vector<uint8_t>& got) {
                PrimaryCameraFinder finder;
                EngRenderView v{};
                if (!RendererDriver::primaryView(finder, world, target, rt->luts(), {}, &host, v)) {
                    std::printf("  FAIL  no primary camera's view\n");
                    ++g_failures;
                    return false;
                }
                return captureContract(driver, v, index, got) || (++g_failures, false);
            };
            if (surface) {
                std::printf("\n-- through a camera entity --\n");
                const float black[4] = {0, 0, 0, 1};
                world.delete_with<Transform>();
                sc.build(world, rt->primitives(), false);
                cameraAt(black);
                std::vector<uint8_t> got;
                if (throughCamera(surface, got)) held("lit_cube (camera)", sc.name, got);
                if (driver.provider()->caps & ENG_RENDERER_CAP_EDITOR) {
                    const EngSurface viewport = driver.createEditorViewport(kSize, kSize, why);
                    CHECK(viewport != 0, "an editor viewport%s%s", viewport ? "" : ": ", why.c_str());
                    if (viewport && throughCamera(viewport, got)) held("lit_cube (editor viewport)", sc.name, got);
                    if (viewport) driver.destroySurface(viewport);
                }
                world.delete_with<Transform>();
                const float grey[4] = {0.5f, 0.5f, 0.5f, 1};
                cameraAt(grey);
                if (throughCamera(surface, got)) {
                    // What the pipeline makes of it: decoded, tone mapped (the
                    // clear is in the linear scene target), encoded. 116; the
                    // colour taken as linear would read about 181.
                    const float lin = colour::srgbToLinear(0.5f);
                    const int want = int(std::lround(colour::linearToSrgb(display::pbrNeutral({lin, lin, lin}).r) * 255.0f));
                    const uint8_t* corner = &got[0];
                    const uint8_t* mid = &got[((size_t)kSize / 2 * kSize + kSize / 2) * 4];
                    auto near = [&](const uint8_t* q) {
                        return std::abs(int(q[0]) - want) <= 2 && std::abs(int(q[1]) - want) <= 2 &&
                               std::abs(int(q[2]) - want) <= 2;
                    };
                    CHECK(near(corner) && near(mid), "a camera's 0.5 sRGB clear reads back as %d: %u %u %u, %u %u %u",
                          want, corner[0], corner[1], corner[2], mid[0], mid[1], mid[2]);
                }
            }
            driver.destroy();
        }
    }
    engDestroyWorld(cworld);
    engDestroyEngine(engine);
    if (result) return result;
    std::printf("%s\n", g_failures ? "FAILED" : "passed");
    return g_failures ? 1 : 0;
}

}  // namespace

int main(int argc, char** argv) {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    if (argc > 1 && std::strcmp(argv[1], "--contract") == 0) return contractMain();
    const bool record = argc > 1 && std::strcmp(argv[1], "--record") == 0;
    const char* brk = argc > 2 && std::strcmp(argv[1], "--break") == 0 ? argv[2] : nullptr;
    if (argc > 1 && !record && !brk) {
        std::printf("usage: render_golden_test [--record | --break tonemap|light | --contract]\n");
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
        // comes from instance data (vs_instanced.slang), not u_model. The second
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
