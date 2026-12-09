// ── editor_imgui_shaders_test — the editor's UI shaders load in this bgfx ─────
//
// The ImGui renderer's shaders were once checked-in binaries in shader format
// v11, which bgfx 1.172 (WO-101 stage 5) refused, so the editor's UI program
// failed to create on every platform and no test noticed, because none created
// it. They are built from Slang now (src/editor/imgui/imgui_shader_blobs.h,
// WO-147). This test creates both and links them into a program, which bgfx
// refuses when the stages' varyings disagree. bgfx checks a shader's format
// before the renderer sees it, so the Noop renderer is enough to catch a stale
// or malformed blob.
#include "editor/imgui/imgui_shader_blobs.h"

#include <cstdio>

#include "gpu_test_device.h"

static int g_failures = 0;
#define CHECK(c, ...) do { if (c) { std::printf("  ok    "); std::printf(__VA_ARGS__); std::printf("\n"); } \
    else { std::printf("  FAIL  "); std::printf(__VA_ARGS__); std::printf("\n"); ++g_failures; } } while (0)

int main() {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    std::printf("editor_imgui_shaders_test: the ImGui shaders load and link\n");
    if (!initTestDevice()) return 1;

    const bgfx::ShaderHandle vs = imguiVertexShader();
    const bgfx::ShaderHandle fs = imguiFragmentShader();
    CHECK(bgfx::isValid(vs), "vs_imgui (format v%u) loads", (unsigned)IMGUI_VS[3]);
    CHECK(bgfx::isValid(fs), "fs_imgui (format v%u) loads", (unsigned)IMGUI_FS[3]);
    const bgfx::ProgramHandle program = bgfx::createProgram(vs, fs, true);
    CHECK(bgfx::isValid(program), "the program links");
    if (bgfx::isValid(program)) bgfx::destroy(program);

    bgfx::frame();
    shutdownTestDevice();
    if (g_failures) {
        std::printf("\neditor_imgui_shaders_test: %d FAILURE(S)\n", g_failures);
        return 1;
    }
    std::printf("\neditor_imgui_shaders_test: ALL PASS\n");
    return 0;
}
