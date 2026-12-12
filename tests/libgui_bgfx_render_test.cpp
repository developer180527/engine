// ── libgui_bgfx_render_test — libgui's bgfx renderer agrees with libgui ─────
//
// libgui is drawn with bgfx (src/render/ui; WO-104, WO-067). Its shaders
// are a port of libgui's ui.wgsl at one render contract version, and read one
// vertex layout. This test, with no GPU (bgfx's Noop renderer):
//   - the linked libgui passes the renderer's own checks (ABI, contract,
//     vertex layout), so a libgui update that changes any of them fails here;
//   - a different contract version is refused, by name;
//   - every compiled libgui shader blob loads in this bgfx;
//   - a frame of the mesh form fits the chunk limits the renderer sets.
//   - an atlas page that changes is made again with its pixels, not updated.
#include "render/ui/libgui_shader_blobs.h"
#include "render/ui/libgui_bgfx.h"
#include <bgfx/bgfx.h>

#include <cstdio>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

#include "gpu_test_device.h"

static int g_failures = 0;
#define CHECK(c, ...) do { if (c) { std::printf("  ok    "); std::printf(__VA_ARGS__); std::printf("\n"); } \
    else { std::printf("  FAIL  "); std::printf(__VA_ARGS__); std::printf("\n"); ++g_failures; } } while (0)

int main() {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    std::printf("libgui_bgfx_render_test: libgui's bgfx renderer matches the linked libgui\n");

    std::string error;
    const bool ok = libguicheck::checkLibrary(error);
    CHECK(ok, "linked libgui (ABI %u, contract %u) passes the renderer's checks%s%s",
          libgui_abi_version(), libgui_contract_version(), ok ? "" : ": ", error.c_str());

    error.clear();
    const uint32_t other = libguicheck::kShaderContract + 1;
    CHECK(!libguicheck::checkContract(other, error) &&
          error.find("contract " + std::to_string(other)) != std::string::npos &&
          error.find("src/render/ui/shaders") != std::string::npos,
          "contract %u is refused by name: %s", other, error.c_str());

    if (!initTestDevice()) return 1;
    const bgfx::ShaderHandle vs = libguiVertexShader();
    const bgfx::ShaderHandle fs = libguiFragmentShader();
    CHECK(bgfx::isValid(vs) && bgfx::isValid(fs), "libgui's shaders load on %s",
          bgfx::getRendererName(bgfx::getRendererType()));
    // The program, which bgfx refuses when the stages' varyings disagree.
    const bgfx::ProgramHandle program = bgfx::createProgram(vs, fs, true);
    CHECK(bgfx::isValid(program), "libgui's program links");
    if (bgfx::isValid(program)) bgfx::destroy(program);
    bgfx::frame();
    shutdownTestDevice();

    // A busy frame in the mesh form: every chunk within the renderer's limits.
    std::ifstream f(LIBGUI_FONT_PATH, std::ios::binary);
    std::vector<uint8_t> font((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    CHECK(!font.empty(), "font %s read (%zu bytes)", LIBGUI_FONT_PATH, font.size());
    LibguiUi* ui = font.empty() ? nullptr : libgui_ui_new(font.data(), font.size());
    CHECK(ui != nullptr, "libgui_ui_new");
    if (ui) {
        LibguiBgfx renderer;   // prepareUi needs no device: no texture exists yet
        renderer.prepareUi(ui);
        libgui_begin_frame(ui, 1280.0f, 800.0f, 2.0f, 1.0f / 60.0f);
        for (int i = 0; i < 400; ++i)
            libgui_button(ui, ("button " + std::to_string(i)).c_str());
        libgui_end_frame(ui);
        uint64_t chunks = 0, verts = 0;
        const LibguiMeshChunk* ch = libgui_mesh_chunks(ui, &chunks);
        libgui_mesh_vertices(ui, &verts);
        bool within = ch != nullptr && chunks > 0;
        for (uint64_t i = 0; within && i < chunks; ++i)
            within = ch[i].vertex_count <= 16384 && ch[i].index_count > 0;
        CHECK(within, "%llu vertices in %llu chunk(s), each within 16384",
              (unsigned long long)verts, (unsigned long long)chunks);
        renderer.releaseUi(ui);
        libgui_ui_free(ui);
    }

    // An atlas page that changes is made again with its pixels, never updated
    // in place: bgfx's update path costs about 68 MB of driver memory on Metal
    // (BUG-0275). A new handle each time the page moves; the same one while
    // it does not.
    if (font.empty() || !initTestDevice()) {
        CHECK(false, "a device and a Ui for the atlas checks");
    } else {
        LibguiUi* au = libgui_ui_new(font.data(), font.size());
        LibguiBgfx renderer;   // initialised: render() draws with its vertex layout
        std::string why;
        CHECK(renderer.init(why), "the renderer initialises on the Noop device%s%s", why.empty() ? "" : ": ", why.c_str());
        renderer.prepareUi(au);
        auto frameWith = [&](const char* text) {
            libgui_begin_frame(au, 320.0f, 200.0f, 1.0f, 1.0f / 60.0f);
            libgui_label(au, text);
            libgui_end_frame(au);
            renderer.render(au, 0, 320, 200, LibguiBgfx::Output::Screen);
            bgfx::frame();
            return renderer.atlasPage(au, 0);
        };
        const bgfx::TextureHandle first = frameWith("abc");
        const bgfx::TextureHandle same = frameWith("abc");
        const bgfx::TextureHandle grown = frameWith("xyz 123");
        CHECK(bgfx::isValid(first) && same.idx == first.idx, "the page's texture is kept while the page holds");
        CHECK(bgfx::isValid(grown) && grown.idx != first.idx, "new glyphs: the page is a new texture, made with them");
        renderer.releaseUi(au);
        libgui_ui_free(au);
        renderer.shutdown();
        bgfx::frame();
        shutdownTestDevice();
    }

    if (g_failures) {
        std::printf("\nlibgui_bgfx_render_test: %d FAILURE(S)\n", g_failures);
        return 1;
    }
    std::printf("\nlibgui_bgfx_render_test: ALL PASS\n");
    return 0;
}
