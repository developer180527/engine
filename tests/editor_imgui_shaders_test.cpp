// ── editor_imgui_shaders_test — the editor's UI shaders load in this bgfx ─────
//
// The ImGui renderer's shaders were checked-in binaries in shader format v11.
// bgfx 1.172 (WO-101 stage 5) refuses anything below v12, so the editor's UI
// program failed to create on every platform, and no test noticed, because none
// created it. They are now compiled by this build's shaderc
// (src/editor/imgui/imgui_shader_blobs.h). This test creates every blob in the
// editor's own table, for every renderer it names, and fails on any that bgfx
// refuses. bgfx checks a shader's format before the renderer sees it, so the
// Noop renderer is enough to catch a stale blob.
#include "editor/imgui/imgui_shader_blobs.h"   // first: it configures embedded_shader.h
#include <bgfx/bgfx.h>

#include <cstdio>
#include <cstring>

#include "gpu_test_device.h"

static int g_failures = 0;
#define CHECK(c, ...) do { if (c) { std::printf("  ok    "); std::printf(__VA_ARGS__); std::printf("\n"); } \
    else { std::printf("  FAIL  "); std::printf(__VA_ARGS__); std::printf("\n"); ++g_failures; } } while (0)

// The same table the renderer builds (imgui_bgfx.cpp).
static const bgfx::EmbeddedShader kShaders[] = {
    BGFX_EMBEDDED_SHADER(vs_ocornut_imgui),
    BGFX_EMBEDDED_SHADER(fs_ocornut_imgui),
    BGFX_EMBEDDED_SHADER_END(),
};

int main() {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    std::printf("editor_imgui_shaders_test: every ImGui shader blob loads\n");
    if (!initTestDevice()) return 1;

    for (const bgfx::EmbeddedShader* es = kShaders; es->name != nullptr; ++es) {
        int blobs = 0;
        for (const bgfx::EmbeddedShader::Data* d = es->data;
             d->type != bgfx::RendererType::Count; ++d) {
            if (d->type == bgfx::RendererType::Noop) continue;   // bgfx's stub, not ours
            ++blobs;
            const bgfx::ShaderHandle h = bgfx::createShader(bgfx::makeRef(d->data, d->size));
            CHECK(bgfx::isValid(h), "%s for %s (format v%u) loads",
                  es->name, bgfx::getRendererName(d->type), (unsigned)d->data[3]);
            if (bgfx::isValid(h)) bgfx::destroy(h);
        }
        // An empty table would pass the loop above vacuously.
        CHECK(blobs >= 3, "%s carries a blob per profile built here (%d)", es->name, blobs);
    }

    bgfx::frame();
    shutdownTestDevice();
    if (g_failures) {
        std::printf("\neditor_imgui_shaders_test: %d FAILURE(S)\n", g_failures);
        return 1;
    }
    std::printf("\neditor_imgui_shaders_test: ALL PASS\n");
    return 0;
}
