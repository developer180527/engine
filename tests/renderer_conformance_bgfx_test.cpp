// renderer_conformance_bgfx_test — forward-bgfx passes the renderer contract
// (include/eng/eng_renderer.h, DR-0039, WO-099).
//
// The suite (tests/renderer_conformance/, the C API only) on the bgfx
// renderer's table, with its manifest and the engine's simulation hash, as
// renderer_conformance_test runs it on the null renderer. Then what the table
// draws today, read back through its `capture` part: a view's clear colour,
// sRGB-encoded, over its whole surface or only its viewport, and each
// surface its own picture.
//
// No bgfx device here: exit 77, reported as skipped.
#include "renderer_conformance/renderer_conformance.h"

#include "capi/eng_internal.h"
#include "render/bgfx_renderer_provider.h"
#include "runtime/runtime.h"
#include "runtime/sim_hash.h"

#include <bx/math.h>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <vector>

#ifndef ENGINE_SOURCE_DIR
#error "ENGINE_SOURCE_DIR is the repository root (tests/CMakeLists.txt)"
#endif

namespace {

int g_failures = 0;
void check(bool ok, const char* what) {
    std::printf("  %s  %s\n", ok ? "ok  " : "FAIL", what);
    g_failures += !ok;
}

uint64_t hashWorld(void* engine) {
    return simhash::hashWorld(engInternalRuntime(static_cast<EngEngine*>(engine))->simWorld());
}

EngResult acquireNothing(void*, EngAsset, EngAssetBytes*) { return ENG_ERROR_NOT_FOUND; }
void releaseNothing(void*, EngAsset) {}

int encoded(float linear) {
    const float s = linear <= 0.0031308f ? linear * 12.92f : 1.055f * std::pow(linear, 1.0f / 2.4f) - 0.055f;
    return int(std::lround(s * 255.0f));
}

// What forward-bgfx draws today: clears, read back.
void checkPictures(const EngRendererProvider* P, EngWorld* world) {
    std::printf("forward-bgfx's pictures\n");
    EngRendererHost host{};
    host.struct_size = sizeof host;
    host.acquire_asset = acquireNothing;
    host.release_asset = releaseNothing;
    EngRendererCreateDesc d{};
    d.struct_size = sizeof d;
    d.contract_version = ENG_RENDERER_CONTRACT_VERSION;
    d.world = world;
    d.host = &host;
    void* self = nullptr;
    char reason[256];
    if (P->create(&d, &self, reason, sizeof reason) != ENG_OK) {
        check(false, reason);
        return;
    }
    void* second = nullptr;
    check(P->create(&d, &second, reason, sizeof reason) == ENG_ERROR_REFUSED && !second,
          "a second forward-bgfx while one lives: REFUSED, bgfx is one device per process");
    auto* cap = static_cast<const EngRendererCapture*>(P->query_interface(self, ENG_RENDERER_CAPTURE, 1));
    check(cap != nullptr, "it offers capture 1");
    if (!cap) { P->destroy(self); return; }

    EngSurfaceDesc sd{};
    sd.struct_size = sizeof sd;
    sd.kind = ENG_SURFACE_OFFSCREEN;
    sd.width = 32;
    sd.height = 16;
    EngSurface a = 0, b = 0;
    P->create_surface(self, &sd, &a);
    P->create_surface(self, &sd, &b);
    EngRenderView v[3] = {};
    for (EngRenderView& x : v) {
        x.flags = ENG_VIEW_F_CLEAR;
        x.projection = ENG_PROJECTION_PERSPECTIVE;
        x.fov_y_degrees = 60;
        x.near_plane = 0.1f;
        x.far_plane = 100;
        x.exposure = 1;
        x.clear_color[3] = 1;
    }
    v[0].surface = a;   // a: blue-grey over the whole surface
    v[0].clear_color[0] = 0.2f; v[0].clear_color[1] = 0.4f; v[0].clear_color[2] = 0.6f;
    v[1].surface = a;   // then red from x 16 to 24 only
    v[1].clear_color[0] = 1.0f;
    v[1].viewport[0] = 16; v[1].viewport[2] = 8; v[1].viewport[3] = 16;
    v[2].surface = b;   // b: green
    v[2].clear_color[1] = 1.0f;
    std::vector<unsigned char> pa(32 * 16 * 4), pb(pa.size());
    bool gotA = false, gotB = false;
    for (uint64_t frame = 1; frame < 20 && !(gotA && gotB); ++frame) {
        EngFramePacket f{};
        f.struct_size = sizeof f;
        f.view_count = 3;
        f.views = v;
        f.frame_index = frame;
        if (P->extract(self, &f) != ENG_OK || P->present(self, nullptr) != ENG_OK) break;
        uint64_t n = pa.size();
        gotA = gotA || cap->read_pixels(self, a, pa.data(), &n) == ENG_OK;
        n = pb.size();
        gotB = gotB || cap->read_pixels(self, b, pb.data(), &n) == ENG_OK;
    }
    check(gotA && gotB, "both surfaces read back within 20 frames");
    auto near = [](const unsigned char* p, int r, int g, int bl) {
        return std::abs(p[0] - r) <= 1 && std::abs(p[1] - g) <= 1 && std::abs(p[2] - bl) <= 1 && p[3] == 255;
    };
    auto at = [](std::vector<unsigned char>& px, int x, int y) { return &px[size_t(y * 32 + x) * 4]; };
    if (gotA) {
        check(near(at(pa, 2, 8), encoded(0.2f), encoded(0.4f), encoded(0.6f)),
              "a view's clear colour, linear, is stored sRGB-encoded");
        check(near(at(pa, 20, 8), 255, 0, 0) && near(at(pa, 28, 8), encoded(0.2f), encoded(0.4f), encoded(0.6f)),
              "a second view's viewport clears its rect only, over the first");
    }
    if (gotB) check(near(at(pb, 16, 8), 0, 255, 0), "another surface has its own picture");
    P->destroy(self);
    void* again = nullptr;
    check(P->create(&d, &again, reason, sizeof reason) == ENG_OK && again, "destroyed, a new one can be made");
    if (again) P->destroy(again);
}

// A world read through the C API and drawn: a built-in cube, lit, in front
// of the camera; its light, its place, its parent and its death all seen.
void checkScene(const EngRendererProvider* P, EngEngine* engine) {
    std::printf("forward-bgfx draws the world\n");
    EngWorld* world = nullptr;
    if (engCreateWorld(engine, nullptr, &world) != ENG_OK) { check(false, "a second world"); return; }
    const EngComponent cT = engFindComponent(world, "core.Transform");
    const EngComponent cM = engFindComponent(world, "core.MeshRenderer");
    const EngComponent cL = engFindComponent(world, "core.Light");
    EngMeshRenderer mr{};
    engGetPrimitiveMesh(world, ENG_PRIMITIVE_CUBE, &mr.mesh);
    EngTransform at{};
    at.rotation.w = 1;
    at.scale = {0.5f, 0.5f, 0.5f};
    EngEntity cube = 0, sun = 0, parent = 0;
    engCreateEntity(world, "cube", &cube);
    engAddComponent(world, cube, cT, &at, sizeof at);
    engAddComponent(world, cube, cM, &mr, sizeof mr);
    engCreateEntity(world, "sun", &sun);
    EngTransform sunAt{};
    sunAt.rotation.w = 1;   // shining along its +Z, onto the cube's near face
    sunAt.scale = {1, 1, 1};
    engAddComponent(world, sun, cT, &sunAt, sizeof sunAt);
    engAddComponent(world, sun, cL, nullptr, 0);   // directional, intensity 3

    EngRendererHost host{};
    host.struct_size = sizeof host;
    host.acquire_asset = acquireNothing;
    host.release_asset = releaseNothing;
    EngRendererCreateDesc d{};
    d.struct_size = sizeof d;
    d.contract_version = ENG_RENDERER_CONTRACT_VERSION;
    d.world = world;
    d.host = &host;
    void* self = nullptr;
    char reason[256];
    if (P->create(&d, &self, reason, sizeof reason) != ENG_OK) { check(false, reason); engDestroyWorld(world); return; }
    auto* cap = static_cast<const EngRendererCapture*>(P->query_interface(self, ENG_RENDERER_CAPTURE, 1));
    EngSurfaceDesc sd{};
    sd.struct_size = sizeof sd;
    sd.kind = ENG_SURFACE_OFFSCREEN;
    sd.width = 32;
    sd.height = 32;
    EngSurface s = 0;
    P->create_surface(self, &sd, &s);
    EngRenderView v{};
    v.surface = s;
    v.flags = ENG_VIEW_F_CLEAR;
    v.projection = ENG_PROJECTION_PERSPECTIVE;
    v.fov_y_degrees = 60;
    v.near_plane = 0.1f;
    v.far_plane = 100;
    v.exposure = 0.1f;      // the white light's lit face well under 255
    v.clear_color[3] = 1;   // black
    bx::mtxLookAt(v.view, {0, 0, 4}, {0, 0, 0}, {0, 1, 0}, bx::Handedness::Right);

    std::vector<unsigned char> px(32 * 32 * 4);
    uint64_t frame = 0;
    // The picture after the world's latest change: the frames until it is read back.
    auto picture = [&]() {
        bool got = false;
        for (int n = 0; n < 20; ++n) {
            EngFramePacket f{};
            f.struct_size = sizeof f;
            f.view_count = 1;
            f.views = &v;
            f.frame_index = ++frame;
            if (P->extract(self, &f) != ENG_OK || P->present(self, nullptr) != ENG_OK) return false;
            uint64_t size = px.size();
            // Several frames in, so the one read is the change's, not one before it.
            got = n >= 6 && cap->read_pixels(self, s, px.data(), &size) == ENG_OK;
            if (got) return true;
        }
        return got;
    };
    auto centre = [&]() { const unsigned char* p = &px[(16 * 32 + 16) * 4]; return p[0] + p[1] + p[2]; };
    auto corner = [&]() { const unsigned char* p = &px[(1 * 32 + 1) * 4]; return p[0] + p[1] + p[2]; };

    check(cap && picture(), "read back");
    const int lit = centre();
    check(lit > 30 && corner() == 0, "the cube is drawn at the centre, the clear around it");
    // (No light at all is lit by a default one: render/world/light_packing.h.)
    EngLight red{};
    engGetComponent(world, sun, cL, &red, sizeof red);
    const EngLight white = red;
    red.color = {1, 0, 0};
    engSetComponent(world, sun, cL, &red, sizeof red);
    picture();
    const unsigned char* c = &px[(16 * 32 + 16) * 4];
    // Green and blue keep only the ambient's share; red keeps the light's too.
    check(c[0] > c[1] + 20 && c[0] > c[2] + 20, "its light made red: the cube is red");
    engSetComponent(world, sun, cL, &white, sizeof white);
    picture();
    check(centre() == lit, "and white again: as lit as before");
    EngTransform away = at;
    away.position.x = 50;
    engSetComponent(world, cube, cT, &away, sizeof away);
    picture();
    check(centre() == 0, "moved out of view: gone from the centre");
    engCreateEntity(world, "parent", &parent);
    EngTransform back{};
    back.rotation.w = 1;
    back.scale = {1, 1, 1};
    back.position.x = -50;
    engAddComponent(world, parent, cT, &back, sizeof back);
    engSetEntityParent(world, cube, parent);
    picture();
    check(centre() == lit, "parented back into view: drawn where its parent puts it");
    engSetEntityParent(world, cube, 0);
    picture();
    check(centre() == 0, "unparented: out of view again");
    engSetComponent(world, cube, cT, &at, sizeof at);
    picture();
    check(centre() == lit, "back at the centre");
    {   // A view in a viewport, the right half of a wider surface: the cube at
        // the viewport's centre, over a first view that draws nothing (its
        // near plane past the cube) and clears blue, which the second keeps.
        EngSurfaceDesc wd = sd;
        wd.width = 64;
        EngSurface wide = 0;
        P->create_surface(self, &wd, &wide);
        EngRenderView two[2] = {v, v};
        two[0].surface = two[1].surface = wide;
        two[0].near_plane = 50;
        two[0].clear_color[2] = 1;
        two[1].flags = 0;   // draws over the first's clear
        two[1].viewport[0] = 32; two[1].viewport[2] = 32; two[1].viewport[3] = 32;
        std::vector<unsigned char> w(64 * 32 * 4);
        bool got = false;
        for (int n = 0; n < 20 && !got; ++n) {
            EngFramePacket f{};
            f.struct_size = sizeof f;
            f.view_count = 2;
            f.views = two;
            f.frame_index = ++frame;
            if (P->extract(self, &f) != ENG_OK || P->present(self, nullptr) != ENG_OK) break;
            uint64_t size = w.size();
            got = n >= 6 && cap->read_pixels(self, wide, w.data(), &size) == ENG_OK;
        }
        // Blue as this view's exposure leaves it, the same on both sides.
        auto blue = [&](int x, int y) {
            const unsigned char* p = &w[size_t(y * 64 + x) * 4];
            const unsigned char* left = &w[size_t(16 * 64 + 2) * 4];
            return p[0] == 0 && p[1] == 0 && p[2] > 40 && p[2] == left[2];
        };
        const unsigned char* c = &w[size_t(16 * 64 + 48) * 4];
        check(got && c[0] + c[1] + c[2] == lit && blue(16, 16),
              "a viewport's picture lands in its rect: the cube at its centre");
        check(got && blue(62, 16), "a view that does not clear draws over the last one's picture");
        P->destroy_surface(self, wide);
    }
    engDestroyEntity(world, cube);
    picture();
    check(centre() == 0, "destroyed: not drawn");
    P->destroy(self);
    engDestroyWorld(world);
}

}  // namespace

int main() {
    EngEngineDesc ed = ENG_INIT(EngEngineDesc);
    ed.api_version = ENG_API_VERSION;
    EngEngine* engine = nullptr;
    EngWorld* world = nullptr;
    if (engCreateEngine(&ed, &engine) != ENG_OK || engCreateWorld(engine, nullptr, &world) != ENG_OK) {
        std::printf("FAIL: no headless engine: %s\n", engGetLastErrorMessage());
        return 1;
    }
    const EngRendererProvider* P = engRendererForwardBgfxProvider();
    {   // a device here at all?
        EngRendererHost host{};
        host.struct_size = sizeof host;
        host.acquire_asset = acquireNothing;
        host.release_asset = releaseNothing;
        EngRendererCreateDesc d{};
        d.struct_size = sizeof d;
        d.contract_version = ENG_RENDERER_CONTRACT_VERSION;
        d.world = world;
        d.host = &host;
        void* self = nullptr;
        char reason[256];
        if (P->create(&d, &self, reason, sizeof reason) != ENG_OK) {
            std::printf("skip: %s\n", reason);
            engDestroyWorld(world);
            engDestroyEngine(engine);
            return 77;
        }
        P->destroy(self);
    }
    RendererConformance c;
    c.provider = P;
    c.world = world;
    c.manifest_path = ENGINE_SOURCE_DIR "/src/runtime/renderer-forward-bgfx.provider.json";
    c.hash_world = hashWorld;
    c.hash_user = engine;
    g_failures += runRendererConformance(c);
    checkPictures(P, world);
    engDestroyWorld(world);   // one world at a time: the scene's own, empty, next
    checkScene(P, engine);
    engDestroyEngine(engine);
    std::printf(g_failures ? "\nFAILED: %d\n" : "\nall passed\n", g_failures);
    return g_failures ? 1 : 0;
}
