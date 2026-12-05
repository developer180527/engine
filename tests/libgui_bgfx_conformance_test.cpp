// ── libgui_bgfx_conformance_test — the bgfx port draws what libgui draws ────
//
// libgui ships a CPU reference renderer and a set of conformance scenes, one
// per primitive (libgui.h, "Checking your renderer"). This test draws each
// scene that needs no input with the engine's bgfx renderer for it (src/render/ui)
// on this machine's GPU, reads the pixels back, and compares them with the
// reference. A hand port is nearly right in ways nobody sees until it is put
// beside the reference: a corner a shade off, a dash phase, a triangle seam.
//
// Two cases the scenes alone do not reach: each scene again cut into chunks
// of at most kSmallChunk vertices (the multi-chunk path: indices count from a
// chunk's first vertex, batches from its first index), and two windows with
// their own fonts through one renderer, whose atlas pages reach the same
// version with different glyphs.
//
// Needs a GPU, so it is `local`, not `unit`: CI runners have none.
#include "render/ui/libgui_bgfx.h"
#include <bgfx/bgfx.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

static int g_failures = 0;

// libgui's own GPU parity limits (crates/libgui_wgpu/tests/parity.rs): a pixel
// is wrong when a channel is more than 3 off, and 0.2% of pixels may be. A GPU
// rounds at pixel centres differently from the CPU reference. On Metal
// (2026-12-04) every scene's worst pixel was 1 off, except polygons at 1.5x:
// 4 pixels (0.004%), worst 50 -- and libgui's own wgpu renderer shows exactly
// that, the same scene, share and worst, so it is libgui's, not this port's.
constexpr int    kLoose = 3;
constexpr double kWrongShare = 0.002;
constexpr uint32_t kSmallChunk = 64;   // 16 quads: every scene in several chunks

// Draws `ui`'s finished frame with `renderer` and compares it with the frame's
// reference pixels. False, printed, when too many pixels are wrong.
static bool drawAndCompare(LibguiBgfx& renderer, LibguiUi* ui, const std::string& name) {
    uint32_t rw = 0, rh = 0;
    const uint8_t* want = libgui_reference_pixels(ui, &rw, &rh);
    if (!want || rw == 0 || rh == 0) {
        std::printf("  FAIL  %-36s no reference pixels\n", name.c_str());
        return false;
    }

    const uint64_t rtFlags = BGFX_TEXTURE_RT | BGFX_SAMPLER_U_CLAMP | BGFX_SAMPLER_V_CLAMP;
    bgfx::TextureHandle rt = bgfx::createTexture2D((uint16_t)rw, (uint16_t)rh, false, 1,
                                                   bgfx::TextureFormat::RGBA8, rtFlags);
    bgfx::TextureHandle rb = bgfx::createTexture2D((uint16_t)rw, (uint16_t)rh, false, 1,
                                                   bgfx::TextureFormat::RGBA8,
                                                   BGFX_TEXTURE_BLIT_DST | BGFX_TEXTURE_READ_BACK);
    bgfx::FrameBufferHandle fb = bgfx::createFrameBuffer(1, &rt, false);

    const bgfx::ViewId view = 0;
    bgfx::setViewFrameBuffer(view, fb);
    // The frame starts from libgui's clear colour, as the reference does
    // (sRGB-encoded, straight alpha; premultiplied here like everything else).
    LibguiColor cc{};
    libgui_frame_clear_color(ui, &cc);
    auto byte = [](float v) { return (uint32_t)std::lround(std::fmin(std::fmax(v, 0.0f), 1.0f) * 255.0f); };
    const uint32_t rgba = byte(cc.r * cc.a) << 24 | byte(cc.g * cc.a) << 16 |
                          byte(cc.b * cc.a) << 8 | byte(cc.a);
    bgfx::setViewClear(view, BGFX_CLEAR_COLOR, rgba);
    const bool drew = renderer.render(ui, view, (uint16_t)rw, (uint16_t)rh,
                                      LibguiBgfx::Output::Screen);
    bgfx::TextureRegion dstRegion, srcRegion;
    dstRegion.init(rb);
    srcRegion.init(rt);
    bgfx::blit(1, dstRegion, srcRegion);
    std::vector<uint8_t> got((size_t)rw * rh * 4);
    bgfx::TextureRegion readRegion;
    readRegion.init(rb);
    uint32_t ready = bgfx::read(readRegion, got.data());
    uint32_t frame = bgfx::frame();
    while (frame < ready) frame = bgfx::frame();
    bgfx::destroy(fb);
    bgfx::destroy(rt);
    bgfx::destroy(rb);
    if (!drew) {
        std::printf("  FAIL  %-36s render() refused the Ui\n", name.c_str());
        return false;
    }

    size_t wrong = 0;
    int worst = 0;
    uint32_t wx = 0, wy = 0;
    for (uint32_t y = 0; y < rh; ++y)
        for (uint32_t x = 0; x < rw; ++x) {
            int d = 0;
            for (int c = 0; c < 4; ++c) {
                const size_t i = ((size_t)y * rw + x) * 4 + c;
                d = std::max(d, std::abs((int)got[i] - (int)want[i]));
            }
            if (d > kLoose) ++wrong;
            if (d > worst) { worst = d; wx = x; wy = y; }
        }
    const double share = (double)wrong / ((double)rw * rh);
    const bool ok = share <= kWrongShare;
    std::printf("  %s  %-36s %ux%u  wrong %.3f%%  worst %d at (%u,%u)\n", ok ? "ok  " : "FAIL",
                name.c_str(), rw, rh, share * 100.0, worst, wx, wy);
    if (!ok) {
        const size_t i = ((size_t)wy * rw + wx) * 4;
        std::printf("        at worst: got %d,%d,%d,%d want %d,%d,%d,%d\n", got[i], got[i + 1],
                    got[i + 2], got[i + 3], want[i], want[i + 1], want[i + 2], want[i + 3]);
    }
    return ok;
}

int main(int argc, char** argv) {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    std::vector<float> scales = {1.0f, 1.5f, 2.0f};   // or one, from the command line
    if (argc > 1) scales = {(float)std::atof(argv[1])};
    std::printf("libgui_bgfx_conformance_test: bgfx port vs libgui's reference\n");

    bgfx::renderFrame();   // single-threaded
    bgfx::Init init;
    init.type = bgfx::RendererType::Count;   // the platform's default (Metal on macOS)
    init.swapChain.width = 0;    // headless: no window, no backbuffer
    init.swapChain.height = 0;
    if (!bgfx::init(init)) { std::printf("FAIL bgfx init (no GPU?)\n"); return 1; }
    std::printf("renderer: %s\n", bgfx::getRendererName(bgfx::getRendererType()));
    LibguiBgfx renderer;
    std::string error;
    if (!renderer.init(error)) {
        std::printf("FAIL renderer init: %s\n", error.c_str());
        bgfx::shutdown();
        return 1;
    }

    std::ifstream f(LIBGUI_FONT_PATH, std::ios::binary);
    std::vector<uint8_t> font((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    if (font.empty()) {
        std::printf("FAIL font %s did not read\n", LIBGUI_FONT_PATH);
        renderer.shutdown();
        bgfx::shutdown();
        return 1;
    }

    int scenes = 0;
    for (const float scale : scales)
    for (uint32_t s = 0; s < libgui_conformance_scene_count(); ++s) {
        if (libgui_conformance_scene_needs_input(s)) continue;
        float w = 0, h = 0;
        libgui_conformance_scene_size(s, &w, &h);
        // Whole, then (at the first scale) cut into small chunks.
        for (int chunked = 0; chunked < (scale == scales[0] ? 2 : 1); ++chunked) {
            char name[96];
            std::snprintf(name, sizeof name, "%4.2gx %s%s", scale, libgui_conformance_scene_name(s),
                          chunked ? " (chunked)" : "");
            LibguiUi* ui = libgui_ui_new(font.data(), font.size());
            renderer.prepareUi(ui);
            if (chunked) libgui_set_mesh_limits(ui, kSmallChunk, 0);
            libgui_enable_reference_render(ui, 1);
            for (int pass = 0; pass < 2; ++pass) {   // layout settles on the second
                libgui_begin_frame(ui, w, h, scale, 1.0f);
                libgui_conformance_build(ui, s);
                libgui_end_frame(ui);
            }
            uint64_t chunks = 0;
            libgui_mesh_chunks(ui, &chunks);
            if (chunked && chunks < 2) {
                std::printf("  skip  %-36s one chunk only\n", name);
            } else {
                if (!drawAndCompare(renderer, ui, name)) ++g_failures;
                ++scenes;
            }
            renderer.releaseUi(ui);
            libgui_ui_free(ui);
        }
    }

    // Two windows, each with its own fonts, through one renderer: "Scene" and
    // "Asset" both leave the atlas at version 5, with different glyphs.
    {
        LibguiUi* a = libgui_ui_new(font.data(), font.size());
        LibguiUi* b = libgui_ui_new(font.data(), font.size());
        renderer.prepareUi(a);
        renderer.prepareUi(b);
        libgui_enable_reference_render(a, 1);
        libgui_enable_reference_render(b, 1);
        auto label = [](LibguiUi* ui, const char* text) {
            for (int pass = 0; pass < 2; ++pass) {
                libgui_begin_frame(ui, 160.0f, 40.0f, 2.0f, 1.0f);
                libgui_label(ui, text);
                libgui_end_frame(ui);
            }
        };
        label(a, "Scene");
        label(b, "Asset");
        uint64_t na = 0, nb = 0;
        const LibguiAtlasPage* pa = libgui_frame_atlas_pages(a, &na);
        const LibguiAtlasPage* pb = libgui_frame_atlas_pages(b, &nb);
        if (na && nb && pa[0].version != pb[0].version)
            std::printf("  note  the two atlases are at versions %llu and %llu; the case is weaker\n",
                        (unsigned long long)pa[0].version, (unsigned long long)pb[0].version);
        if (!drawAndCompare(renderer, a, "window A \"Scene\"")) ++g_failures;
        if (!drawAndCompare(renderer, b, "window B \"Asset\", same renderer")) ++g_failures;
        scenes += 2;
        renderer.releaseUi(a);
        renderer.releaseUi(b);
        libgui_ui_free(a);
        libgui_ui_free(b);
    }

    // A Ui the renderer was never given is refused, not drawn.
    {
        LibguiUi* stray = libgui_ui_new(font.data(), font.size());
        libgui_enable_mesh(stray, 1);
        libgui_begin_frame(stray, 64.0f, 64.0f, 1.0f, 1.0f);
        libgui_label(stray, "x");
        libgui_end_frame(stray);
        const bool drew = renderer.render(stray, 0, 64, 64, LibguiBgfx::Output::Screen);
        std::printf("  %s  a Ui prepareUi never saw is refused\n", drew ? "FAIL" : "ok  ");
        if (drew) ++g_failures;
        bgfx::frame();
        libgui_ui_free(stray);
    }

    renderer.shutdown();
    bgfx::frame();
    bgfx::shutdown();
    if (scenes == 0) { std::printf("FAIL: no scenes ran\n"); return 1; }
    if (g_failures) {
        std::printf("\nlibgui_bgfx_conformance_test: %d of %d scene(s) FAILED\n", g_failures, scenes);
        return 1;
    }
    std::printf("\nlibgui_bgfx_conformance_test: %d scenes ALL PASS\n", scenes);
    return 0;
}
