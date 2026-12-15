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
// With a display, a real window too (the engine's own platform, as a game's
// window is made), so the suite's window checks run: frames into it, a
// resize, vsync off and on (WO-099 slice 14). Without one they say "skip";
// CI's Linux leg gives it Xvfb.
//
// No bgfx device here: exit 77, reported as skipped.
#include "renderer_conformance/renderer_conformance.h"

#include "capi/eng_internal.h"
#include "render/bgfx_renderer_provider.h"
#include "render/material.h"
#include "render/primitive_library.h"
#include "render/skinned_vertex.h"
#include "animation/skin_palette.h"
#include <assetlib/material_asset.h>
#include <assetlib/mesh_asset.h>
#include <assetlib/texture_asset.h>
#include <filesystem>
#include <fstream>
#include <nlohmann/json.hpp>
#include <iterator>
#include <string>
#include "runtime/runtime.h"
#include "runtime/platform/platform.h"
#include "runtime/sim_hash.h"

#include <bx/math.h>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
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
EngResult findNothing(void*, EngAssetKind, const char*, EngAsset*) { return ENG_ERROR_NOT_FOUND; }
EngResult noPose(void*, EngEntity, const float**, uint32_t*) { return ENG_ERROR_NOT_FOUND; }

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
    host.find_asset = findNothing;
    host.get_pose = noPose;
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
    {   // A resize with a read in flight: bgfx writes the read into pixels the
        // old target held (kept until then, not freed under it; ASan's lane
        // sees a write after free), and nothing is captured at the new size
        // before a frame is presented at it (no colour texture to copy yet).
        const EngRenderView one[1] = {v[2]};
        EngFramePacket f{};
        f.struct_size = sizeof f;
        f.view_count = 1;
        f.views = one;
        f.frame_index = 100;
        check(P->extract(self, &f) == ENG_OK && P->present(self, nullptr) == ENG_OK, "b presented again");
        uint64_t n = pb.size();
        check(cap->read_pixels(self, b, pb.data(), &n) == ENG_NOT_READY, "a read of b asked for: in flight");
        check(P->resize_surface(self, b, 16, 8) == ENG_OK, "b resized with its read in flight");
        std::vector<unsigned char> small(16 * 8 * 4);
        n = small.size();
        check(cap->read_pixels(self, b, small.data(), &n) == ENG_NOT_READY,
              "nothing captured at the new size before a frame is presented at it");
        bool got = false;
        for (uint64_t frame = 101; frame < 121 && !got; ++frame) {
            f.frame_index = frame;
            if (P->extract(self, &f) != ENG_OK || P->present(self, nullptr) != ENG_OK) break;
            n = small.size();
            got = cap->read_pixels(self, b, small.data(), &n) == ENG_OK;
        }
        check(got && small[(4 * 16 + 8) * 4 + 1] >= 254, "then b reads back green at its new size");
    }
    P->destroy(self);
    // Its block from project.json (config_json): shadow_resolution, and
    // nothing else, each refusal by name.
    auto refused = [&](const char* json, const char* says) {
        void* s = nullptr;
        d.config_json = json;
        return P->create(&d, &s, reason, sizeof reason) == ENG_ERROR_INVALID_ARGUMENT && !s &&
               std::strstr(reason, says) != nullptr;
    };
    check(refused("[1]", "not a JSON object") && refused("{", "not a JSON object"),
          "a config block that is not a JSON object: refused");
    check(refused("{\"shadow_res\": 1024}", "unknown key 'shadow_res'"), "an unknown key: refused by name");
    check(refused("{\"shadow_resolution\": 100}", "256 to 8192") &&
              refused("{\"shadow_resolution\": 9000}", "256 to 8192") &&
              refused("{\"shadow_resolution\": \"1024\"}", "256 to 8192"),
          "a shadow resolution outside 256 to 8192, or not a number: refused");
    d.config_json = "{\"shadow_resolution\": 512}";
    void* again = nullptr;
    check(P->create(&d, &again, reason, sizeof reason) == ENG_OK && again,
          "destroyed, a new one can be made, with its block");
    if (again) P->destroy(again);
    d.config_json = nullptr;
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
    host.find_asset = findNothing;
    host.get_pose = noPose;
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
    {   // A parent with no Transform yet: the child is drawn at its own numbers,
        // and under the parent the frame the parent gets one. The parent losing
        // it again leaves the child drawn, at its own numbers (the copy follows
        // what changed, and a child waits for its parent).
        EngEntity bare = 0;
        engCreateEntity(world, "bare", &bare);
        engSetEntityParent(world, cube, bare);
        picture();
        check(centre() == 0, "a parent with no Transform: drawn at its own numbers, out of view");
        engAddComponent(world, bare, cT, &back, sizeof back);
        picture();
        check(centre() == lit, "its parent given a Transform: drawn where the parent puts it");
        engRemoveComponent(world, bare, cT);
        picture();
        check(centre() == 0, "its parent's Transform taken: at its own numbers again");
        engSetComponent(world, cube, cT, &at, sizeof at);
        picture();
        check(centre() == lit, "and still drawn: moved to the centre, it is there");
        engSetEntityParent(world, cube, 0);
        engDestroyEntity(world, bare);
        engSetComponent(world, cube, cT, &away, sizeof away);
        picture();
        check(centre() == 0, "freed and moved away again");
    }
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
    {   // Debug lines (CAP_DEBUG_DRAW): drawn into the view the frame they are
        // in, and gone the next. A red line across the top third.
        check((P->caps & ENG_RENDERER_CAP_DEBUG_DRAW) != 0, "forward-bgfx draws debug lines");
        EngDebugLine line{{-3, 0.9f, 0}, {3, 0.9f, 0}, {1, 0, 0}, 0};
        auto redRow = [&]() {
            for (int y = 6; y < 14; ++y) {
                const unsigned char* q = &px[size_t(y * 32 + 16) * 4];
                if (q[0] > q[1] + 20 && q[0] > q[2] + 20) return true;
            }
            return false;
        };
        bool got = false;
        for (int n = 0; n < 20 && !got; ++n) {
            EngFramePacket f{};
            f.struct_size = sizeof f;
            f.view_count = 1;
            f.views = &v;
            f.debug_lines = &line;
            f.debug_line_count = 1;
            f.frame_index = ++frame;
            if (P->extract(self, &f) != ENG_OK || P->present(self, nullptr) != ENG_OK) break;
            uint64_t size = px.size();
            got = n >= 6 && cap->read_pixels(self, s, px.data(), &size) == ENG_OK;
        }
        check(got && redRow() && centre() == lit, "a debug line in the packet: drawn, red, over the scene");
        picture();
        check(!redRow(), "the next frame without it: gone");
    }
    {   // Another world (contract 7): the editor's Play shows the simulation's
        // copy, and Stop the authored world again. A second engine's world: an
        // engine holds one.
        EngEngineDesc ed = ENG_INIT(EngEngineDesc);
        ed.api_version = ENG_API_VERSION;
        EngEngine* engine2 = nullptr;
        EngWorld* other = nullptr;
        if (engCreateEngine(&ed, &engine2) != ENG_OK || engCreateWorld(engine2, nullptr, &other) != ENG_OK) {
            check(false, "a second engine and world");
        } else {
            check(P->set_world(self, other) == ENG_OK, "set_world(an empty world)");
            picture();
            check(centre() == 0 && corner() == 0, "nothing of the first world drawn");
            const EngComponent oT = engFindComponent(other, "core.Transform");
            const EngComponent oM = engFindComponent(other, "core.MeshRenderer");
            EngMeshRenderer omr{};
            engGetPrimitiveMesh(other, ENG_PRIMITIVE_CUBE, &omr.mesh);
            EngEntity ocube = 0;
            engCreateEntity(other, "cube", &ocube);
            engAddComponent(other, ocube, oT, &at, sizeof at);
            engAddComponent(other, ocube, oM, &omr, sizeof omr);
            picture();
            check(centre() > 30, "a cube made in it while it is read: drawn (no light: the default one)");
            // The first world changes while the other is read: seen on return.
            engSetComponent(world, cube, cT, &away, sizeof away);
            check(P->set_world(self, world) == ENG_OK, "back to the first world");
            picture();
            check(centre() == 0, "its change while unread: seen, the cube away");
            engSetComponent(world, cube, cT, &at, sizeof at);
            picture();
            check(centre() == lit, "and its changes read again from there: back, lit as before");
            engDestroyWorld(other);   // never read again: nothing of it is touched
            engDestroyEngine(engine2);
            picture();
            check(centre() == lit, "the other world ended: frames go on");
        }
    }
    engDestroyEntity(world, cube);
    picture();
    check(centre() == 0, "destroyed: not drawn");
    P->destroy(self);
    engDestroyWorld(world);
}

// ── Assets from acquired bytes: the engine's cooked formats ──
// A host serving real cooked bytes (assetlib's writers): a cube whose embedded
// material names a texture beside it, the texture, and a .material.
constexpr uint32_t kCubeMesh = 1000;   // past the built-in meshes' ids
constexpr uint32_t kBlueMaterial = 7;
constexpr uint32_t kScreenMaterial = 8;   // samples a surface (contract 5)
constexpr uint32_t kOtherScreen = 10;     // samples another, made after the first goes
constexpr EngAsset kRedTexture = ENG_ASSET(ENG_ASSET_KIND_TEXTURE, 5);
constexpr EngAsset kLut = ENG_ASSET(ENG_ASSET_KIND_OTHER, 9);
std::string cubeText(const char* rgb, const char* domainMin) {
    std::string t = std::string("LUT_3D_SIZE 2\nDOMAIN_MIN ") + domainMin + "\n";
    for (int i = 0; i < 8; ++i) t += std::string(rgb) + "\n";
    return t;
}
struct CookedHost {
    std::vector<uint8_t> mesh, texture, material, screen, otherScreen;
    std::string lut;                  // a .cube's text, ENG_ASSET_KIND_OTHER
    int textureNotReady = 0;          // frames the texture still answers NOT_READY
    bool meshAsTexture = false;       // the mesh's bytes claim another kind
    int acquires = 0, outstanding = 0, finds = 0;
};
EngResult cookedAcquire(void* user, EngAsset a, EngAssetBytes* out) {
    auto* h = static_cast<CookedHost*>(user);
    const std::vector<uint8_t>* bytes = nullptr;
    if (a == ENG_ASSET(ENG_ASSET_KIND_MESH, kCubeMesh)) {
        bytes = &h->mesh;
        out->kind = h->meshAsTexture ? ENG_ASSET_KIND_TEXTURE : ENG_ASSET_KIND_MESH;
        out->name = "test/cube.cmesh";
    } else if (a == kRedTexture) {
        if (h->textureNotReady > 0) return ENG_NOT_READY;
        bytes = &h->texture;
        out->kind = ENG_ASSET_KIND_TEXTURE;
        out->name = "test/red.ctex";
    } else if (a == ENG_ASSET(ENG_ASSET_KIND_MATERIAL, kBlueMaterial)) {
        bytes = &h->material;
        out->kind = ENG_ASSET_KIND_MATERIAL;
        out->name = "test/blue.cmat";
    } else if (a == ENG_ASSET(ENG_ASSET_KIND_MATERIAL, kScreenMaterial)) {
        bytes = &h->screen;
        out->kind = ENG_ASSET_KIND_MATERIAL;
        out->name = "test/screen.cmat";
    } else if (a == ENG_ASSET(ENG_ASSET_KIND_MATERIAL, kOtherScreen)) {
        bytes = &h->otherScreen;
        out->kind = ENG_ASSET_KIND_MATERIAL;
        out->name = "test/other.cmat";
    } else if (a == kLut) {
        out->kind = ENG_ASSET_KIND_OTHER;
        out->name = "test/grade.cube";
        out->bytes = h->lut.data();
        out->size = h->lut.size();
        out->profile = "engine-cooked";
        ++h->acquires;
        ++h->outstanding;
        return ENG_OK;
    } else {
        return ENG_ERROR_NOT_FOUND;
    }
    out->bytes = bytes->data();
    out->size = bytes->size();
    out->profile = "engine-cooked";
    ++h->acquires;
    ++h->outstanding;
    return ENG_OK;
}
void cookedRelease(void* user, EngAsset) { --static_cast<CookedHost*>(user)->outstanding; }
EngResult cookedFind(void* user, EngAssetKind kind, const char* path, EngAsset* out) {
    ++static_cast<CookedHost*>(user)->finds;
    if (kind != ENG_ASSET_KIND_TEXTURE || std::string(path) != "test/red.ctex") return ENG_ERROR_NOT_FOUND;
    *out = kRedTexture;
    return ENG_OK;
}

std::vector<uint8_t> fileBytes(const std::filesystem::path& p) {
    std::ifstream f(p, std::ios::binary);
    return {std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>()};
}
std::vector<uint8_t> cookedTexture(const std::filesystem::path& dir, uint8_t r, uint8_t g, uint8_t b) {
    assetlib::TextureAsset t;
    t.header.width = t.header.height = 2;
    t.header.colourSpace = assetlib::kTexColourSrgb;
    for (int i = 0; i < 4; ++i) t.pixels.insert(t.pixels.end(), {r, g, b, 255});
    assetlib::saveTexture(t, dir / "t.ctex");
    return fileBytes(dir / "t.ctex");
}

void checkCookedAssets(const EngRendererProvider* P, EngEngine* engine) {
    std::printf("forward-bgfx draws assets from their cooked bytes\n");
    const std::filesystem::path dir = std::filesystem::temp_directory_path() / "eng_bgfx_cooked_test";
    std::filesystem::create_directories(dir);
    CookedHost h;
    {
        assetlib::MeshAsset m;
        std::vector<Vertex> v;
        std::vector<uint32_t> idx;
        PrimitiveLibrary::cubeGeometry(v, idx);
        m.header.vertexFlags = Vertex::kVertexFlags;
        m.header.vertexStride = sizeof(Vertex);
        m.header.vertexCount = uint32_t(v.size());
        m.header.indexCount = uint32_t(idx.size());
        m.header.submeshCount = 1;
        m.header.materialCount = 1;
        for (int i = 0; i < 3; ++i) { m.header.boundsMin[i] = -1; m.header.boundsMax[i] = 1; }
        m.vertexData.assign(reinterpret_cast<const uint8_t*>(v.data()),
                            reinterpret_cast<const uint8_t*>(v.data() + v.size()));
        m.indexData.assign(reinterpret_cast<const uint8_t*>(idx.data()),
                           reinterpret_cast<const uint8_t*>(idx.data() + idx.size()));
        assetlib::MeshSubmesh sub;
        sub.indexCount = m.header.indexCount;
        m.submeshes.push_back(sub);
        assetlib::CookedMaterial cm;
        cm.flags = assetlib::kMatFlag_HasBaseColor;
        std::snprintf(cm.baseColorPath, sizeof cm.baseColorPath, "red.ctex");
        m.materials.push_back(cm);
        assetlib::saveMesh(m, dir / "cube.cmesh");
        h.mesh = fileBytes(dir / "cube.cmesh");
        h.texture = cookedTexture(dir, 255, 0, 0);
        assetlib::MaterialAsset ma;   // the standard shader's interface, blue
        ma.name = "blue";
        ma.uniforms.push_back({Material::kStdColorBlock, {0, 0, 1, 1}});
        ma.uniforms.push_back({Material::kStdParamsBlock, {0, 0.7f, 0, 0}});
        assetlib::MaterialTexture tb;
        tb.name = "baseColor";
        tb.uniform = "s_baseColor";
        tb.stage = 0;
        tb.fallback = "white";
        ma.textures.push_back(tb);
        assetlib::saveMaterial(ma, dir / "blue.cmat");
        h.material = fileBytes(dir / "blue.cmat");
    }
    check(!h.mesh.empty() && !h.texture.empty() && !h.material.empty(), "cooked a mesh, a texture and a material");

    EngWorld* world = nullptr;
    if (engCreateWorld(engine, nullptr, &world) != ENG_OK) { check(false, "a world"); return; }
    const EngComponent cT = engFindComponent(world, "core.Transform");
    const EngComponent cM = engFindComponent(world, "core.MeshRenderer");
    const EngComponent cL = engFindComponent(world, "core.Light");
    EngTransform at{};
    at.rotation.w = 1;
    at.scale = {0.5f, 0.5f, 0.5f};
    EngEntity cube = 0, sun = 0;
    engCreateEntity(world, "cube", &cube);
    engAddComponent(world, cube, cT, &at, sizeof at);
    EngMeshRenderer mr{kCubeMesh, 0};
    check(engAddComponent(world, cube, cM, &mr, sizeof mr) == ENG_OK, "a MeshRenderer naming the cooked mesh");
    EngTransform sunAt{};
    sunAt.rotation.w = 1;
    sunAt.scale = {1, 1, 1};
    engCreateEntity(world, "sun", &sun);
    engAddComponent(world, sun, cT, &sunAt, sizeof sunAt);
    engAddComponent(world, sun, cL, nullptr, 0);

    EngRendererHost host{};
    host.struct_size = sizeof host;
    host.user = &h;
    host.acquire_asset = cookedAcquire;
    host.release_asset = cookedRelease;
    host.find_asset = cookedFind;
    host.get_pose = noPose;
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
    sd.width = sd.height = 32;
    EngSurface s = 0;
    P->create_surface(self, &sd, &s);
    EngRenderView v{};
    v.surface = s;
    v.flags = ENG_VIEW_F_CLEAR;
    v.projection = ENG_PROJECTION_PERSPECTIVE;
    v.fov_y_degrees = 60;
    v.near_plane = 0.1f;
    v.far_plane = 100;
    v.exposure = 0.1f;
    v.clear_color[3] = 1;
    bx::mtxLookAt(v.view, {0, 0, 4}, {0, 0, 0}, {0, 1, 0}, bx::Handedness::Right);

    std::vector<unsigned char> px(32 * 32 * 4);
    uint64_t frame = 0;
    bool released = true;   // every acquire released before the next frame
    auto picture = [&](const EngAsset* reloaded = nullptr, uint32_t count = 0) {
        bool got = false;
        for (int n = 0; n < 20 && !got; ++n) {
            EngFramePacket f{};
            f.struct_size = sizeof f;
            f.view_count = 1;
            f.views = &v;
            f.frame_index = ++frame;
            if (n == 0 && count) { f.reloaded_assets = reloaded; f.reloaded_asset_count = count; }
            if (P->extract(self, &f) != ENG_OK || P->present(self, nullptr) != ENG_OK) return;
            released = released && h.outstanding == 0;
            uint64_t size = px.size();
            got = n >= 6 && cap->read_pixels(self, s, px.data(), &size) == ENG_OK;
        }
    };
    const unsigned char* c = &px[(16 * 32 + 16) * 4];
    auto sum = [&] { return c[0] + c[1] + c[2]; };

    h.textureNotReady = 1000;
    picture();
    check(sum() == 0, "its texture still loading: the mesh waits, not drawn");
    h.textureNotReady = 0;
    picture();
    check(c[0] > 60 && c[0] > c[1] + 20 && c[0] > c[2] + 20, "loaded: the cube is drawn with its red texture");
    check(h.finds > 0, "the texture found by its path beside the mesh");
    mr.material_override = kBlueMaterial;
    engSetComponent(world, cube, cM, &mr, sizeof mr);
    picture();
    check(c[2] > c[0] + 20 && c[2] > c[1] + 20, "a .material override from its bytes: blue");
    mr.material_override = 0;
    engSetComponent(world, cube, cM, &mr, sizeof mr);
    h.texture = cookedTexture(dir, 0, 255, 0);
    picture(&kRedTexture, 1);
    check(c[1] > c[0] + 20 && c[1] > c[2] + 20, "its texture reloaded: the cube made again, green");
    h.meshAsTexture = true;
    const EngAsset meshAsset = ENG_ASSET(ENG_ASSET_KIND_MESH, kCubeMesh);
    picture(&meshAsset, 1);
    check(sum() == 0, "reloaded as another kind: refused, not drawn");
    h.meshAsTexture = false;
    picture(&meshAsset, 1);
    check(c[1] > c[0] + 20, "and back: drawn again");
    // A view's grade_lut, read from its bytes: a .cube sending all to blue.
    h.lut = cubeText("0 0 1", "0 0 0");
    v.grade_lut = kLut;
    picture();
    check(c[0] < 10 && c[1] < 10 && c[2] > 40, "a view's grade_lut from its bytes: graded blue");
    h.lut = cubeText("0 0 1", "-0.05 -0.05 -0.05");
    picture(&kLut, 1);
    check(c[1] > c[0] + 20 && c[1] > c[2] + 20, "reloaded as a scene-linear LUT: refused, ungraded");
    v.grade_lut = 0;

    // A material sampling a surface (contract 5): a world panel's shape. The
    // panel surface gets its picture from a view's clear; the cube shows it.
#if ENGINE_WITH_GAME_UI
    check((P->caps & ENG_RENDERER_CAP_SURFACE_TEXTURE) != 0, "forward-bgfx has CAP_SURFACE_TEXTURE");
#else
    // A build without game UI (TSan on Apple) has no surfaces to sample.
    if (!(P->caps & ENG_RENDERER_CAP_SURFACE_TEXTURE)) {
        std::printf("  --    no CAP_SURFACE_TEXTURE in a build without game UI: no surface to sample\n");
        P->destroy(self);
        engDestroyWorld(world);
        std::error_code ec;
        std::filesystem::remove_all(dir, ec);
        return;
    }
#endif
    EngSurface panel = 0;
    sd.width = sd.height = 16;
    P->create_surface(self, &sd, &panel);
    auto screenOf = [&](EngSurface on, const char* file) {
        assetlib::MaterialAsset ma;
        ma.name = "screen";
        ma.uniforms.push_back({Material::kStdColorBlock, {1, 1, 1, 1}});
        ma.uniforms.push_back({Material::kStdParamsBlock, {0, 1, 0, 0}});
        assetlib::MaterialTexture tb;
        tb.name = "baseColor";
        tb.uniform = "s_baseColor";
        tb.stage = 0;
        tb.fallback = "white";
        tb.path = "engine://surface/" + std::to_string(on);
        ma.textures.push_back(tb);
        assetlib::saveMaterial(ma, dir / file);
        return fileBytes(dir / file);
    };
    h.screen = screenOf(panel, "screen.cmat");
    EngRenderView pv{};
    pv.surface = panel;
    pv.flags = ENG_VIEW_F_CLEAR;
    pv.projection = ENG_PROJECTION_PERSPECTIVE;
    pv.fov_y_degrees = 60;
    pv.near_plane = 0.1f;
    pv.far_plane = 10;
    pv.exposure = 1;
    pv.clear_color[0] = 1;
    pv.clear_color[3] = 1;
    // Looking away from the cube: the panel is its clear colour alone.
    bx::mtxLookAt(pv.view, {0, 0, 4}, {0, 0, 8}, {0, 1, 0}, bx::Handedness::Right);
    auto withPanel = [&](bool drawPanel) {
        bool got = false;
        const EngRenderView both[2] = {pv, v};
        for (int n = 0; n < 20 && !got; ++n) {
            EngFramePacket f{};
            f.struct_size = sizeof f;
            f.view_count = drawPanel ? 2 : 1;
            f.views = drawPanel ? both : &v;
            f.frame_index = ++frame;
            if (P->extract(self, &f) != ENG_OK || P->present(self, nullptr) != ENG_OK) return;
            uint64_t size = px.size();
            got = n >= 6 && cap->read_pixels(self, s, px.data(), &size) == ENG_OK;
        }
    };
    mr.material_override = kScreenMaterial;
    engSetComponent(world, cube, cM, &mr, sizeof mr);
    withPanel(false);
    check(sum() < 30, "the surface never drawn: black");
    withPanel(true);
    check(c[0] > 60 && c[0] > c[1] + 20 && c[0] > c[2] + 20, "drawn red: the cube samples it, red");
    pv.clear_color[0] = 0;
    pv.clear_color[2] = 1;
    withPanel(true);
    check(c[2] > 60 && c[2] > c[0] + 20 && c[2] > c[1] + 20, "drawn blue: the cube follows, blue");
    withPanel(false);
    check(c[2] > 60 && c[2] > c[0] + 20, "not drawn again: its last picture stays");
    P->destroy_surface(self, panel);
    withPanel(false);
    const int lo = std::min({int(c[0]), int(c[1]), int(c[2])}), hi = std::max({int(c[0]), int(c[1]), int(c[2])});
    check(lo > 40 && hi - lo < 20, "the surface destroyed: the material's fallback, white");
    // Another surface sampled after: its copy may take the first's place in
    // the renderer's tables, and the first material must not show it.
    EngSurface other = 0;
    P->create_surface(self, &sd, &other);
    h.otherScreen = screenOf(other, "other.cmat");
    EngEntity far = 0;   // out of the camera's sight, its material resolved all the same
    EngTransform farAt = at;
    farAt.position = {100, 0, 0};
    engCreateEntity(world, "far", &far);
    engAddComponent(world, far, cT, &farAt, sizeof farAt);
    EngMeshRenderer farMr{kCubeMesh, kOtherScreen};
    engAddComponent(world, far, cM, &farMr, sizeof farMr);
    pv.surface = other;
    pv.clear_color[0] = pv.clear_color[1] = 1;   // yellow
    pv.clear_color[2] = 0;
    withPanel(true);
    const int lo2 = std::min({int(c[0]), int(c[1]), int(c[2])}), hi2 = std::max({int(c[0]), int(c[1]), int(c[2])});
    char said[96];
    std::snprintf(said, sizeof said, "another surface sampled after it: still white, not its picture (%d %d %d)", c[0],
                  c[1], c[2]);
    check(lo2 > 40 && hi2 - lo2 < 20, said);
    engDestroyEntity(world, far);
    P->destroy_surface(self, other);
    mr.material_override = 0;
    engSetComponent(world, cube, cM, &mr, sizeof mr);
    // A resize it cannot draw at is refused before anything goes: the surface
    // keeps its size and its picture (the review of 1d8e52f).
    picture();
    unsigned char before[4];
    std::memcpy(before, c, 4);
    check(P->resize_surface(self, s, 60000, 32) == ENG_ERROR_INVALID_ARGUMENT, "a resize past the GPU's size: refused");
    std::memset(px.data(), 0, px.size());
    picture();   // read into the 32x32 buffer: refused as too small had it grown
    check(std::memcmp(before, c, 4) == 0 && c[1] > c[0] + 20, "and the surface still draws at 32x32, the same picture");
    check(P->resize_surface(self, s, 48, 48) == ENG_OK && P->resize_surface(self, s, 32, 32) == ENG_OK,
          "a resize it can draw at, and back");
    picture();
    check(c[1] > c[0] + 20, "drawn again after it");
    check(released, "every acquire released within its frame");
    P->destroy(self);
    check(h.outstanding == 0 && h.acquires > 0, "destroyed: nothing held");
    engDestroyWorld(world);
    std::error_code ec;
    std::filesystem::remove_all(dir, ec);
}

}  // namespace

// ── Poses: the engine animates, the renderer skins (contract 4) ──
// A skinned cube, every vertex on bone 0; the host's get_pose moves it.
constexpr uint32_t kSkinnedMesh = 1002;
struct SkinHost {
    std::vector<uint8_t> mesh;
    std::vector<float> pose;          // empty: no pose
    bool inExtract = false;
    int calls = 0, outside = 0, outstanding = 0;
};
EngResult skinAcquire(void* user, EngAsset a, EngAssetBytes* out) {
    auto* h = static_cast<SkinHost*>(user);
    if (a != ENG_ASSET(ENG_ASSET_KIND_MESH, kSkinnedMesh)) return ENG_ERROR_NOT_FOUND;
    out->kind = ENG_ASSET_KIND_MESH;
    out->name = "test/skinned.cmesh";
    out->bytes = h->mesh.data();
    out->size = h->mesh.size();
    out->profile = "engine-cooked";
    ++h->outstanding;
    return ENG_OK;
}
void skinRelease(void* user, EngAsset) { --static_cast<SkinHost*>(user)->outstanding; }
EngResult skinPose(void* user, EngEntity, const float** matrices, uint32_t* bones) {
    auto* h = static_cast<SkinHost*>(user);
    ++h->calls;
    if (!h->inExtract) ++h->outside;
    if (h->pose.empty()) return ENG_ERROR_NOT_FOUND;
    *matrices = h->pose.data();
    *bones = uint32_t(h->pose.size() / 16);
    return ENG_OK;
}

void checkSkinned(const EngRendererProvider* P, EngEngine* engine) {
    std::printf("forward-bgfx skins a mesh in the engine's pose\n");
    const std::filesystem::path dir = std::filesystem::temp_directory_path() / "eng_bgfx_skinned_test";
    std::filesystem::create_directories(dir);
    SkinHost h;
    {
        std::vector<Vertex> v;
        std::vector<uint32_t> idx;
        PrimitiveLibrary::cubeGeometry(v, idx);
        std::vector<SkinnedVertex> sv(v.size());
        for (size_t i = 0; i < v.size(); ++i) {
            std::memcpy(sv[i].position, v[i].position, sizeof sv[i].position);
            std::memcpy(sv[i].normal, v[i].normal, sizeof sv[i].normal);
            std::memcpy(sv[i].tangent, v[i].tangent, sizeof sv[i].tangent);
            std::memcpy(sv[i].uv, v[i].uv, sizeof sv[i].uv);
            sv[i].weights[0] = 1;
        }
        assetlib::MeshAsset m;
        m.header.vertexFlags = SkinnedVertex::kVertexFlags;
        m.header.vertexStride = sizeof(SkinnedVertex);
        m.header.vertexCount = uint32_t(sv.size());
        m.header.indexCount = uint32_t(idx.size());
        m.header.submeshCount = 1;
        m.header.materialCount = 1;
        m.header.boneCount = 1;
        m.header.version = 7;   // the cookers' current, with a skinned payload and bone maps
        for (int i = 0; i < 3; ++i) { m.header.boundsMin[i] = -1; m.header.boundsMax[i] = 1; }
        m.vertexData.assign(reinterpret_cast<const uint8_t*>(sv.data()),
                            reinterpret_cast<const uint8_t*>(sv.data() + sv.size()));
        m.indexData.assign(reinterpret_cast<const uint8_t*>(idx.data()),
                           reinterpret_cast<const uint8_t*>(idx.data() + idx.size()));
        assetlib::MeshSubmesh sub;
        sub.indexCount = m.header.indexCount;
        m.submeshes.push_back(sub);
        m.materials.push_back(assetlib::CookedMaterial{});
        assetlib::CookedBone bone{};
        std::snprintf(bone.name, sizeof bone.name, "root");
        bone.parentIndex = -1;
        bone.bindRotation[3] = 1;
        for (int i = 0; i < 3; ++i) bone.bindScale[i] = 1;
        for (int i = 0; i < 4; ++i) bone.inverseBindMatrix[i * 5] = bone.localBindMatrix[i * 5] = 1;
        m.bones.push_back(bone);
        assetlib::saveMesh(m, dir / "skinned.cmesh");
        h.mesh = fileBytes(dir / "skinned.cmesh");
    }
    check(!h.mesh.empty(), "cooked a skinned cube, one bone");

    EngWorld* world = nullptr;
    if (engCreateWorld(engine, nullptr, &world) != ENG_OK) { check(false, "a world"); return; }
    const EngComponent cT = engFindComponent(world, "core.Transform");
    const EngComponent cM = engFindComponent(world, "core.MeshRenderer");
    const EngComponent cL = engFindComponent(world, "core.Light");
    EngTransform at{};
    at.rotation.w = 1;
    at.scale = {0.5f, 0.5f, 0.5f};
    EngEntity cube = 0, sun = 0;
    engCreateEntity(world, "zombie", &cube);
    engAddComponent(world, cube, cT, &at, sizeof at);
    EngMeshRenderer mr{kSkinnedMesh, 0};
    engAddComponent(world, cube, cM, &mr, sizeof mr);
    EngTransform sunAt{};
    sunAt.rotation.w = 1;
    sunAt.scale = {1, 1, 1};
    engCreateEntity(world, "sun", &sun);
    engAddComponent(world, sun, cT, &sunAt, sizeof sunAt);
    engAddComponent(world, sun, cL, nullptr, 0);

    EngRendererHost host{};
    host.struct_size = sizeof host;
    host.user = &h;
    host.acquire_asset = skinAcquire;
    host.release_asset = skinRelease;
    host.find_asset = findNothing;
    host.get_pose = skinPose;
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
    sd.width = sd.height = 32;
    EngSurface s = 0;
    P->create_surface(self, &sd, &s);
    EngRenderView v{};
    v.surface = s;
    v.flags = ENG_VIEW_F_CLEAR;
    v.projection = ENG_PROJECTION_PERSPECTIVE;
    v.fov_y_degrees = 60;
    v.near_plane = 0.1f;
    v.far_plane = 100;
    v.exposure = 0.1f;
    v.clear_color[3] = 1;
    bx::mtxLookAt(v.view, {0, 0, 4}, {0, 0, 0}, {0, 1, 0}, bx::Handedness::Right);
    std::vector<unsigned char> px(32 * 32 * 4);
    uint64_t frame = 0;
    auto picture = [&]() {
        bool got = false;
        for (int n = 0; n < 20 && !got; ++n) {
            EngFramePacket f{};
            f.struct_size = sizeof f;
            f.view_count = 1;
            f.views = &v;
            f.frame_index = ++frame;
            h.inExtract = true;
            const EngResult e = P->extract(self, &f);
            h.inExtract = false;
            if (e != ENG_OK || P->present(self, nullptr) != ENG_OK) return;
            uint64_t size = px.size();
            got = n >= 6 && cap->read_pixels(self, s, px.data(), &size) == ENG_OK;
        }
    };
    const unsigned char* c = &px[(16 * 32 + 16) * 4];
    const unsigned char* right = &px[(16 * 32 + 29) * 4];
    auto lit = [](const unsigned char* q) { return q[0] + q[1] + q[2] > 30; };
    auto identity = [] {
        std::vector<float> m(16, 0.0f);
        for (int i = 0; i < 4; ++i) m[size_t(i) * 5] = 1;
        return m;
    };

    picture();
    check(lit(c) && !lit(right), "no pose: drawn in its bind pose, at the centre");
    check(h.calls > 0 && h.outside == 0, "the pose asked for during extract only");
    h.pose = identity();
    h.pose[12] = 3.0f;   // bone 0 three units along x, in the mesh's space (1.5 in the world's)
    picture();
    check(!lit(c) && lit(right), "posed: bone 0 moved right, the cube with it");
    h.pose = identity();
    picture();
    check(lit(c) && !lit(right), "posed back: at the centre");
    h.pose.assign(size_t(anim::SkinPalettePool::kMaxBones + 1) * 16, 0.0f);
    for (int i = 0; i < 4; ++i) h.pose[size_t(i) * 5] = 1;
    h.pose[12] = 3.0f;
    picture();
    check(lit(c) && !lit(right), "a pose past what a palette holds: its bind pose, not a crash");
    engDestroyEntity(world, cube);
    picture();
    check(!lit(c), "the entity destroyed: gone");
    check(h.outstanding == 0, "every acquire released");
    P->destroy(self);
    engDestroyWorld(world);
    std::error_code ec;
    std::filesystem::remove_all(dir, ec);
}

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
    host.find_asset = findNothing;
    host.get_pose = noPose;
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
    // A second engine's world for set_world: an engine holds one world.
    EngEngine* engine2 = nullptr;
    EngWorld* other = nullptr;
    if (engCreateEngine(&ed, &engine2) != ENG_OK || engCreateWorld(engine2, nullptr, &other) != ENG_OK) {
        std::printf("FAIL: no second headless engine: %s\n", engGetLastErrorMessage());
        return 1;
    }
    // A window, where there is a display: hidden, as the engine makes a
    // game's before its first frame. ENGINE_CONFORMANCE_WINDOW=require makes
    // its absence a failure (CI's Xvfb leg: a skip there would hide the point).
    std::unique_ptr<IPlatform> platform = makeDefaultPlatform();
    PlatformConfig pcfg;
    pcfg.title = "renderer_conformance_bgfx_test";
    pcfg.width = 320;
    pcfg.height = 180;
    pcfg.startHidden = true;
    const bool haveDisplay = platform && platform->windowControl() && !platform->monitors().empty();
    const bool windowed = haveDisplay && platform->init(pcfg) && platform->nativeWindowHandle();
    const char* need = std::getenv("ENGINE_CONFORMANCE_WINDOW");
    if (!windowed) {
        std::printf("%s a real window: %s\n", need && std::strcmp(need, "require") == 0 ? "FAIL" : "skip",
                    haveDisplay ? "the platform made none" : "no display");
        if (need && std::strcmp(need, "require") == 0) ++g_failures;
    }
    RendererConformance c;
    c.provider = P;
    if (windowed) {
        c.native_window = platform->nativeWindowHandle();
        c.native_display = platform->nativeDisplayHandle();
    }
    c.world = world;
    c.other_world = other;
    c.manifest_path = ENGINE_SOURCE_DIR "/src/runtime/renderer-forward-bgfx.provider.json";
#if !ENGINE_WITH_GAME_UI
    // The manifest is the full build's, which hosts the editor; one without
    // game UI cannot (no CAP_EDITOR), so it is held to the manifest without it.
    const std::filesystem::path noUi = std::filesystem::temp_directory_path() / "forward-bgfx-no-ui.provider.json";
    {
        std::ifstream in(c.manifest_path);
        nlohmann::json m = nlohmann::json::parse(in, nullptr, false);
        if (m.is_object() && m.contains("capabilities") && m["capabilities"].is_array()) {
            nlohmann::json caps = nlohmann::json::array();
            for (const auto& cap : m["capabilities"]) if (cap != "editor") caps.push_back(cap);
            m["capabilities"] = caps;
        }
        std::ofstream(noUi) << m.dump(2);
    }
    const std::string noUiPath = noUi.string();
    c.manifest_path = noUiPath.c_str();
#endif
    c.hash_world = hashWorld;
    c.hash_user = engine;
    g_failures += runRendererConformance(c);
    if (windowed) platform->shutdown();
    platform.reset();
    engDestroyWorld(other);
    engDestroyEngine(engine2);
    checkPictures(P, world);
    engDestroyWorld(world);   // one world at a time: the scene's own, empty, next
    checkScene(P, engine);
    checkCookedAssets(P, engine);
    checkSkinned(P, engine);
    engDestroyEngine(engine);
    std::printf(g_failures ? "\nFAILED: %d\n" : "\nall passed\n", g_failures);
    return g_failures ? 1 : 0;
}
