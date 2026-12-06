// ui_panel_render_test — a UI panel on a surface in the scene, in pixels
// (WO-067 step 3b, docs/contracts/game-ui.md).
//
// An offscreen renderer draws a lit plane whose material is a libgui panel's
// texture: the panel's top half red, its bottom half blue. The scene is read
// back (Renderer::readPixels, as render_golden_test does) and checked:
//
//   1. the panel is on the plane: red above the centre, blue below, the
//      background around it neither: the texture is bound, the panel's top
//      edge is the plane's -Z, and the frame drawn into it is the one built
//   2. its colours come through as an sRGB texture's do: beside it, the same
//      plane with an ordinary sRGB texture of the same colours, lit and seen
//      the same, reads back within 6 of it (not paler, as a double encode
//      is, nor darker, as a missing one is)
//   3. a frame built later replaces the picture (the halves swapped), one
//      engine frame after it is built, and a panel not rebuilt keeps it
//   4. releasing the panel frees its texture and material
//
// The picture is written beside the test (ui_panel_render.png) every run, to
// look at. No GPU: skipped (77).
#include <algorithm>
#include <cstdlib>
#include <cstdio>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

#include <flecs.h>
#define STB_IMAGE_WRITE_IMPLEMENTATION
#define STB_IMAGE_WRITE_STATIC
#include <stb_image_write.h>

#include <libgui.h>

#include "animation/skeleton_registry.h"
#include "components/light.h"
#include "components/mesh_renderer.h"
#include "core/transform.h"
#include "render/asset_registry.h"
#include "render/gpu_bgfx.h"
#include "render/material.h"
#include "render/material_registry.h"
#include "render/primitive_library.h"
#include "render/renderer.h"
#include "render/texture_registry.h"
#include "render/view_math.h"

#ifndef LIBGUI_FONT_PATH
#error "LIBGUI_FONT_PATH: the build passes the bundled font's path"
#endif

namespace {

constexpr int kSize = 256;
constexpr int kSkip = 77;
int g_failures = 0;
#define CHECK(c, ...) do { if (!(c)) { std::printf("  FAIL  " __VA_ARGS__); std::printf("\n"); ++g_failures; } \
                           else { std::printf("  ok    " __VA_ARGS__); std::printf("\n"); } } while (0)

LibguiColor rgba(float r, float g, float b) { LibguiColor c; c.r = r; c.g = g; c.b = b; c.a = 1.0f; return c; }

LibguiLayout grow(int axis) {
    LibguiLayout l{};
    l.axis = (uint8_t)axis;
    l.width.kind = LIBGUI_SIZE_GROW;  l.width.value = 1.0f;
    l.height.kind = LIBGUI_SIZE_GROW; l.height.value = 1.0f;
    return l;
}

// The panel: two halves, top and bottom, filled.
void build(LibguiUi* ui, LibguiColor top, LibguiColor bottom) {
    libgui_begin_frame(ui, 200.0f, 100.0f, 1.0f, 1.0f / 60.0f);
    libgui_open_container(ui, libgui_id_from_name("col"), grow(1), LibguiFrame{});
    LibguiFrame f{};
    f.fill = top;
    libgui_open_container(ui, libgui_id_from_name("top"), grow(1), f);
    libgui_close_container(ui);
    f.fill = bottom;
    libgui_open_container(ui, libgui_id_from_name("bottom"), grow(1), f);
    libgui_close_container(ui);
    libgui_close_container(ui);
    libgui_end_frame(ui);
}

// The panel filled with an image the game made (createUiImage).
void buildImage(LibguiUi* ui, uint64_t image) {
    libgui_begin_frame(ui, 200.0f, 100.0f, 1.0f, 1.0f / 60.0f);
    libgui_open_container(ui, libgui_id_from_name("col"), grow(1), LibguiFrame{});
    libgui_viewport(ui, "picture", image);
    libgui_close_container(ui);
    libgui_end_frame(ui);
}

struct Px { int r, g, b; };
Px at(const std::vector<uint8_t>& img, int x, int y) {
    const size_t i = ((size_t)y * kSize + x) * 4;
    return { img[i], img[i + 1], img[i + 2] };
}

// Frames until the read back hands one over.
bool capture(Renderer& r, const float view[16], const float proj[16], std::vector<uint8_t>& out) {
    out.assign((size_t)kSize * kSize * 4, 0);
    for (int i = 0; i < 3; ++i) { r.renderScene(view, proj); r.frame(); }
    for (int i = 0; i < 16; ++i) {
        uint64_t size = out.size();
        const EngResult res = r.readPixels(DisplayView::Scene, out.data(), &size);
        if (res == ENG_OK) return true;
        if (res != ENG_NOT_READY) return false;
        r.renderScene(view, proj);
        r.frame();
    }
    return false;
}

}  // namespace

int main() {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    std::printf("ui_panel_render_test\n");
    std::ifstream ff(LIBGUI_FONT_PATH, std::ios::binary);
    std::vector<uint8_t> font((std::istreambuf_iterator<char>(ff)), std::istreambuf_iterator<char>());
    if (font.empty()) { std::printf("  FAIL  cannot read %s\n", LIBGUI_FONT_PATH); return 1; }

    flecs::world world;
    AssetRegistry assets;
    TextureRegistry textures;
    MaterialRegistry materials;
    SkeletonRegistry skeletons;
    Renderer r;
    r.setOffscreen(true);
    if (!r.init(nullptr, kSize, kSize, world, assets, textures, materials, skeletons)) {
        std::printf("  skip  no GPU device here: %s\n", r.initError().c_str());
        return kSkip;
    }
    PrimitiveLibrary prims;
    prims.init(assets);

    LibguiUi* ui = libgui_ui_new(font.data(), font.size());
    CHECK(ui != nullptr, "a libgui Ui");
    if (!ui) return 1;
    CHECK(!r.prepareUi(ui), "an offscreen renderer draws no UI over a backbuffer it does not have");
    const size_t texturesBefore = textures.textureCount(), materialsBefore = materials.materialCount();
    const uint32_t material = r.prepareUiPanel(ui, 400, 200);   // 200 x 100 units at 2x
    CHECK(material != 0, "but a panel it draws into its texture: material %u", material);
    CHECK(textures.textureCount() == texturesBefore + 1 && materials.materialCount() == materialsBefore + 1,
          "one texture and one material, in the registries");
    CHECK(r.prepareUiPanel(ui, 400, 200) == material, "preparing it again gives the same material");

    // A 1.3 x 0.65 plane 3 ahead of the camera and left of centre, its face
    // (+Y) turned to it (+90 degrees about X), its top (-Z) up; a sun behind
    // the camera shining along -Z onto it.
    Transform pt;
    pt.position = {-0.7f, 0.0f, -3.0f};
    pt.rotation = bx::fromAxisAngle({1, 0, 0}, 1.5707963f);
    pt.scale = {1.3f, 1.0f, 0.65f};
    MeshRenderer mr;
    mr.mesh = prims.plane();
    mr.materialOverride = MaterialHandle{material};
    world.entity().set<Transform>(pt).set<MeshRenderer>(mr);
    Transform st;
    Light sun;
    sun.type = LightType::Directional;
    sun.intensity = 3.0f;
    sun.castShadows = false;
    world.entity().set<Transform>(st).set<Light>(sun);

    // The reference: the same plane mirrored right of centre (so lit and seen
    // the same, highlight included), with an ordinary sRGB texture of the same
    // two colours, sampled as a cooked base-colour texture is. It is what the
    // panel should look like.
    const uint8_t refPixels[4 * 4 * 4] = {
#define RED 230, 26, 26, 255
#define BLU 26, 51, 230, 255
        RED, RED, RED, RED,  RED, RED, RED, RED,  BLU, BLU, BLU, BLU,  BLU, BLU, BLU, BLU,
#undef RED
#undef BLU
    };
    const bgfx::TextureHandle refTex = bgfx::createTexture2D(
        4, 4, false, 1, bgfx::TextureFormat::RGBA8,
        BGFX_TEXTURE_SRGB | BGFX_SAMPLER_U_CLAMP | BGFX_SAMPLER_V_CLAMP, bgfx::copy(refPixels, sizeof refPixels));
    const TextureHandle refTexture = textures.addTexture(Texture(gpu::fromBgfx(refTex), 4, 4));
    const float white[4] = { 1.0f, 1.0f, 1.0f, 1.0f };
    const MaterialHandle refMaterial =
        materials.addMaterial(Material::standard(white, 1.0f, 0.0f, refTexture), "the reference");
    Transform rt = pt;
    rt.position = {0.7f, 0.0f, -3.0f};
    MeshRenderer rm = mr;
    rm.materialOverride = refMaterial;
    world.entity().set<Transform>(rt).set<MeshRenderer>(rm);

    float view[16], proj[16];
    viewmath::lookAt(view, {0, 0, 0}, {0, 0, -1}, {0, 1, 0});
    viewmath::perspective(proj, 50.0f, 1.0f, 0.1f, 50.0f, r.homogeneousDepth());

    const LibguiColor red = rgba(0.9f, 0.1f, 0.1f), blue = rgba(0.1f, 0.2f, 0.9f);
    build(ui, red, blue);
    r.submitUi(ui);
    std::vector<uint8_t> img;
    CHECK(capture(r, view, proj, img), "the scene is read back");
    stbi_write_png("ui_panel_render.png", kSize, kSize, 4, img.data(), kSize * 4);

    // 1. On the plane, the right way up.
    // 0.7 either side of centre is 64 pixels; a half's middle 15 above or below.
    const int c = kSize / 2, px = c - 64, rx = c + 64;
    const Px top = at(img, px, c - 15), bottom = at(img, px, c + 15), outside = at(img, 4, 4);
    std::printf("        top %d,%d,%d  bottom %d,%d,%d  outside %d,%d,%d\n", top.r, top.g, top.b,
                bottom.r, bottom.g, bottom.b, outside.r, outside.g, outside.b);
    CHECK(top.r > top.b + 60 && top.r > top.g + 60, "above the centre: the panel's top half, red");
    CHECK(bottom.b > bottom.r + 60, "below the centre: its bottom half, blue");
    CHECK(std::abs(outside.r - outside.b) < 20, "outside the plane: neither");

    // 2. Colours as colours: red is bright and clean, not washed toward white.
    const Px refTop = at(img, rx, c - 15), refBottom = at(img, rx, c + 15);
    std::printf("        reference top %d,%d,%d  bottom %d,%d,%d\n", refTop.r, refTop.g, refTop.b,
                refBottom.r, refBottom.g, refBottom.b);
    auto near = [](Px a, Px b) { return std::abs(a.r - b.r) <= 6 && std::abs(a.g - b.g) <= 6 && std::abs(a.b - b.b) <= 6; };
    CHECK(near(top, refTop) && near(bottom, refBottom),
          "the panel looks as an sRGB texture of its colours does, lit the same");

    // 3. A later frame replaces it; a frame not submitted leaves it.
    build(ui, blue, red);
    r.submitUi(ui);
    CHECK(capture(r, view, proj, img), "read back after the halves swap");
    Px t2 = at(img, px, c - 15), b2 = at(img, px, c + 15);
    CHECK(t2.b > t2.r + 60 && b2.r > b2.b + 60, "the new frame is the picture: blue above, red below");
    for (int i = 0; i < 5; ++i) { r.renderScene(view, proj); r.frame(); }   // nothing submitted
    CHECK(capture(r, view, proj, img), "read back with no frame submitted since");
    t2 = at(img, px, c - 15);
    CHECK(t2.b > t2.r + 60, "a panel not rebuilt keeps its picture");

    // 3b. An image the game made from pixels (engUiCreateImage): green over
    // magenta, drawn the right way up, and gone when destroyed.
    {
        uint8_t pixels[2 * 2 * 4];
        for (int i = 0; i < 2; ++i) {   // top row green, bottom row magenta
            uint8_t* row = pixels + i * 8;
            const uint8_t c[4] = {uint8_t(i ? 220 : 30), uint8_t(i ? 30 : 220), uint8_t(i ? 220 : 30), 255};
            std::memcpy(row, c, 4);
            std::memcpy(row + 4, c, 4);
        }
        CHECK(r.createUiImage(0, 2, pixels) == 0 && r.createUiImage(2, 2, nullptr) == 0, "no size or no pixels: no image");
        const uint64_t image = r.createUiImage(2, 2, pixels);
        CHECK(image != 0, "an image from pixels: libgui texture %llu", (unsigned long long)image);
        buildImage(ui, image);
        r.submitUi(ui);
        CHECK(capture(r, view, proj, img), "read back with the image on the panel");
        const Px it = at(img, px, c - 20), ib = at(img, px, c + 20);
        std::printf("        image top %d,%d,%d  bottom %d,%d,%d\n", it.r, it.g, it.b, ib.r, ib.g, ib.b);
        CHECK(it.g > it.r + 60 && it.g > it.b + 60, "the image's top row is at the top: green");
        CHECK(ib.r > ib.g + 60 && ib.b > ib.g + 60, "its bottom row at the bottom: magenta");
        r.destroyUiImage(image);
        r.destroyUiImage(image);   // twice: nothing
        buildImage(ui, image);     // a frame still naming it draws nothing there
        r.submitUi(ui);
        CHECK(capture(r, view, proj, img), "read back after the image is destroyed");
    }

    // 4. Released: its texture and material go.
    world.delete_with<MeshRenderer>();
    materials.removeMaterial(refMaterial);
    textures.removeTexture(refTexture);
    r.releaseUi(ui);
    CHECK(textures.textureCount() == texturesBefore && materials.materialCount() == materialsBefore,
          "releasing the panel frees its texture and material");
    libgui_ui_free(ui);
    world.delete_with<Transform>();
    r.shutdown();
    if (g_failures) { std::printf("\nui_panel_render_test: %d FAILURE(S)\n", g_failures); return 1; }
    std::printf("\nui_panel_render_test: ALL PASS\n");
    return 0;
}
