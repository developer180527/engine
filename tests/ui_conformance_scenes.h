#pragma once
// ── ui_conformance_scenes — libgui's scenes against its CPU reference ───────
//
// libgui_bgfx_conformance_test's method, for a renderer's UI pass that a test
// drives directly (wgpu's WO-148, librhi's WO-153): each of libgui's
// conformance scenes that needs no input, at each scale, drawn on this
// machine's GPU, read back and compared with libgui's CPU reference at
// libgui's own parity limits. Also each scene cut into chunks of 64 vertices
// (each chunk's indices count from its first vertex: the base vertex), two
// windows with their own fonts through one pass, a Ui given new glyphs after
// its first frame (the atlas page written again), and a Ui the pass never
// saw, refused. The pass is reached through Hooks, so the scenes are the same
// for every renderer.
#include <libgui.h>

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <string>
#include <vector>

namespace uiconf {

constexpr int kLoose = 3;               // libgui's parity limits (crates/libgui_wgpu/tests/parity.rs)
constexpr double kWrongShare = 0.002;
constexpr uint32_t kSmallChunk = 64;

struct Hooks {
    std::function<void(LibguiUi*)> prepare, release;
    std::function<uint32_t()> atlasUploads;
    // ui's finished frame into a w x h RGBA8 UNORM target cleared to libgui's
    // clear colour (premultiplied, as the reference starts), read back as
    // RGBA8 rows; `drew` false when the pass refused the Ui.
    std::function<std::vector<uint8_t>(LibguiUi*, uint32_t, uint32_t, bool&)> draw;
};

// The clear colour each draw starts from.
inline void clearColour(LibguiUi* ui, float out[4]) {
    LibguiColor cc{};
    libgui_frame_clear_color(ui, &cc);
    out[0] = cc.r * cc.a;
    out[1] = cc.g * cc.a;
    out[2] = cc.b * cc.a;
    out[3] = cc.a;
}

inline bool drawAndCompare(const Hooks& h, LibguiUi* ui, const std::string& name) {
    uint32_t rw = 0, rh = 0;
    const uint8_t* want = libgui_reference_pixels(ui, &rw, &rh);
    if (!want || !rw || !rh) {
        std::printf("  FAIL  %-36s no reference pixels\n", name.c_str());
        return false;
    }
    bool drew = false;
    const std::vector<uint8_t> got = h.draw(ui, rw, rh, drew);
    if (!drew || got.size() < size_t(rw) * rh * 4) {
        std::printf("  FAIL  %-36s the pass refused the Ui\n", name.c_str());
        return false;
    }
    size_t wrong = 0;
    int worst = 0;
    uint32_t wx = 0, wy = 0;
    for (uint32_t y = 0; y < rh; ++y)
        for (uint32_t x = 0; x < rw; ++x) {
            int d = 0;
            for (int c = 0; c < 4; ++c) {
                const size_t i = (size_t(y) * rw + x) * 4 + c;
                d = std::max(d, std::abs(int(got[i]) - int(want[i])));
            }
            if (d > kLoose) ++wrong;
            if (d > worst) { worst = d; wx = x; wy = y; }
        }
    const double share = double(wrong) / (double(rw) * rh);
    const bool ok = share <= kWrongShare;
    std::printf("  %s  %-36s %ux%u  wrong %.3f%%  worst %d at (%u,%u)\n", ok ? "ok  " : "FAIL", name.c_str(), rw, rh,
                share * 100.0, worst, wx, wy);
    return ok;
}

// Every case; the checks run, failures added to `failures`.
inline int run(const Hooks& h, const std::vector<float>& scales, const std::vector<uint8_t>& font, int& failures) {
    int scenes = 0;
    for (const float scale : scales)
        for (uint32_t s = 0; s < libgui_conformance_scene_count(); ++s) {
            if (libgui_conformance_scene_needs_input(s)) continue;
            float w = 0, hh = 0;
            libgui_conformance_scene_size(s, &w, &hh);
            for (int chunked = 0; chunked < (scale == scales[0] ? 2 : 1); ++chunked) {
                char name[96];
                std::snprintf(name, sizeof name, "%4.2gx %s%s", scale, libgui_conformance_scene_name(s),
                              chunked ? " (chunked)" : "");
                LibguiUi* ui = libgui_ui_new(font.data(), font.size());
                h.prepare(ui);
                if (chunked) libgui_set_mesh_limits(ui, kSmallChunk, 0);
                libgui_enable_reference_render(ui, 1);
                for (int k = 0; k < 2; ++k) {   // layout settles on the second
                    libgui_begin_frame(ui, w, hh, scale, 1.0f);
                    libgui_conformance_build(ui, s);
                    libgui_end_frame(ui);
                }
                uint64_t chunks = 0;
                libgui_mesh_chunks(ui, &chunks);
                if (chunked && chunks < 2) {
                    std::printf("  skip  %-36s one chunk only\n", name);
                } else {
                    if (!drawAndCompare(h, ui, name)) ++failures;
                    ++scenes;
                }
                h.release(ui);
                libgui_ui_free(ui);
            }
        }

    // Two windows with their own fonts through one pass: both atlases reach
    // the same version with different glyphs.
    {
        LibguiUi* a = libgui_ui_new(font.data(), font.size());
        LibguiUi* b = libgui_ui_new(font.data(), font.size());
        h.prepare(a);
        h.prepare(b);
        libgui_enable_reference_render(a, 1);
        libgui_enable_reference_render(b, 1);
        auto label = [](LibguiUi* ui, const char* text) {
            for (int k = 0; k < 2; ++k) {
                libgui_begin_frame(ui, 160.0f, 40.0f, 2.0f, 1.0f);
                libgui_label(ui, text);
                libgui_end_frame(ui);
            }
        };
        label(a, "Scene");
        label(b, "Asset");
        if (!drawAndCompare(h, a, "window A \"Scene\"")) ++failures;
        if (!drawAndCompare(h, b, "window B \"Asset\", same pass")) ++failures;
        scenes += 2;
        h.release(a);
        h.release(b);
        libgui_ui_free(a);
        libgui_ui_free(b);
    }

    // One Ui drawn, then given text whose glyphs are not in its atlas yet:
    // the page's version moves and the second frame must be drawn from the
    // page written again, not the first frame's.
    {
        LibguiUi* ui = libgui_ui_new(font.data(), font.size());
        h.prepare(ui);
        libgui_enable_reference_render(ui, 1);
        auto label = [&](const char* text) {
            for (int k = 0; k < 2; ++k) {
                libgui_begin_frame(ui, 200.0f, 40.0f, 2.0f, 1.0f);
                libgui_label(ui, text);
                libgui_end_frame(ui);
            }
        };
        label("ab");
        if (!drawAndCompare(h, ui, "\"ab\"")) ++failures;
        const uint32_t uploads = h.atlasUploads();
        label("xyzQW");
        if (!drawAndCompare(h, ui, "then \"xyzQW\", new glyphs")) ++failures;
        const uint32_t after = h.atlasUploads();
        std::printf("  %s  the atlas page was written again (%u uploads)\n", after > uploads ? "ok  " : "FAIL",
                    after - uploads);
        failures += after <= uploads;
        scenes += 2;
        h.release(ui);
        libgui_ui_free(ui);
    }

    // A Ui the pass was never given is refused, not drawn.
    {
        LibguiUi* stray = libgui_ui_new(font.data(), font.size());
        libgui_enable_mesh(stray, 1);
        libgui_begin_frame(stray, 64.0f, 64.0f, 1.0f, 1.0f);
        libgui_label(stray, "x");
        libgui_end_frame(stray);
        bool drew = true;
        h.draw(stray, 64, 64, drew);
        std::printf("  %s  a Ui prepareUi never saw is refused\n", drew ? "FAIL" : "ok  ");
        failures += drew;
        libgui_ui_free(stray);
    }
    return scenes;
}

}  // namespace uiconf
