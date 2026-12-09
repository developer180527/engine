// ── librhi_ui_conformance_test — the librhi pass draws what libgui draws (WO-153)
//
// ui_conformance_scenes.h's cases for the librhi renderer's UI pass
// (render/librhi/librhi_ui.h): libgui's conformance scenes drawn through
// librhi, read back and compared with libgui's CPU reference, as
// wgpu_ui_conformance_test does for wgpu's.
//
// No librhi GPU device (only the Null backend): exit 77, reported as skipped.
#include "render/librhi/librhi_ui.h"
#include "ui_conformance_scenes.h"

#include <rhi/rhi.h>

#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

namespace {

int g_failures = 0;
constexpr int kSkip = 77;

template <class T> T desc() {
    T d{};
    d.struct_size = uint32_t(sizeof(T));
    return d;
}

std::atomic<uint32_t> g_errors{0};

// Draws ui's finished frame into a w x h RGBA8 target cleared to libgui's
// clear colour and reads it back: one list, submitted and waited for.
std::vector<uint8_t> draw(RhiDevice* device, librhiui::UiPass& pass, LibguiUi* ui, uint32_t w, uint32_t h,
                          bool& drew) {
    std::vector<uint8_t> got(size_t(w) * h * 4);
    RhiTextureDesc td = desc<RhiTextureDesc>();
    td.dimension = RHI_TEXTURE_2D;
    td.format = RHI_FORMAT_RGBA8_UNORM;
    td.width = w;
    td.height = h;
    td.usage = RHI_TEXTURE_USAGE_RENDER_TARGET;
    td.debug_name = "librhi_ui_conformance_test target";
    RhiTexture tex{};
    const uint32_t pitch = (w * 4 + 255) / 256 * 256;
    RhiBufferDesc bd = desc<RhiBufferDesc>();
    bd.usage = RHI_BUFFER_USAGE_COPY_DST;
    bd.size = uint64_t(pitch) * h;
    bd.memory = RHI_MEMORY_READBACK;
    RhiBuffer rb{};
    if (rhiCreateTexture(device, &td, &tex) != RHI_SUCCESS || rhiCreateBuffer(device, &bd, &rb) != RHI_SUCCESS) {
        std::printf("  FAIL  no %ux%u target or read-back: %s\n", w, h, rhiGetLastErrorMessage());
        drew = false;
        return got;
    }
    float clear[4];
    uiconf::clearColour(ui, clear);
    RhiCommandList* cl = rhiBeginCommandList(device, RHI_QUEUE_GRAPHICS);
    pass.beginFrame();
    drew = pass.encode(cl, ui, tex, RHI_FORMAT_RGBA8_UNORM, w, h, clear, librhiui::UiPass::Output::Screen);
    RhiTransition t{};
    t.texture = tex;
    t.layout = RHI_LAYOUT_COPY_SRC;
    rhiCmdTransition(cl, &t, 1);
    rhiCmdCopyTextureToBuffer(cl, rb, 0, pitch, tex, nullptr);
    RhiSubmitDesc sub = desc<RhiSubmitDesc>();
    sub.queue = RHI_QUEUE_GRAPHICS;
    sub.lists = &cl;
    sub.list_count = 1;
    const RhiTimelineValue done = rhiQueueSubmit(device, &sub);
    pass.submitted(done);
    rhiWait(device, RHI_QUEUE_GRAPHICS, done);
    rhiInvalidateBuffer(device, rb, 0, UINT64_MAX);
    if (const auto* p = static_cast<const uint8_t*>(rhiMapBuffer(device, rb)))
        for (uint32_t y = 0; y < h; ++y) std::memcpy(&got[size_t(y) * w * 4], p + size_t(y) * pitch, size_t(w) * 4);
    rhiDestroyBuffer(device, rb);
    rhiDestroyTexture(device, tex);
    return got;
}

}  // namespace

int main(int argc, char** argv) {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    std::vector<float> scales = {1.0f, 1.5f, 2.0f};
    if (argc > 1) scales = {float(std::atof(argv[1]))};
    std::printf("librhi_ui_conformance_test: the librhi pass vs libgui's reference\n");
    RhiDeviceDesc dd = desc<RhiDeviceDesc>();
    dd.abi_version = RHI_ABI_VERSION;
    dd.backend = RHI_BACKEND_AUTO;
    dd.validation_user = &g_errors;
    dd.on_validation = [](const char* msg, size_t len, void* u) {
        static_cast<std::atomic<uint32_t>*>(u)->fetch_add(1);
        std::printf("  librhi validation: %.*s\n", int(len), msg);
    };
    RhiDevice* device = nullptr;
    if (rhiCreateDevice(&dd, &device) != RHI_SUCCESS || !device || rhiGetBackend(device) == RHI_BACKEND_NULL) {
        std::printf("  skip  no librhi GPU device here\n");
        if (device) rhiDestroyDevice(device);
        return kSkip;
    }
    librhiui::UiPass pass;
    std::string error;
    if (!pass.init(device, error)) {
        std::printf("FAIL UI pass init: %s\n", error.c_str());
        rhiDestroyDevice(device);
        return 1;
    }
    std::ifstream f(LIBGUI_FONT_PATH, std::ios::binary);
    std::vector<uint8_t> font((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    if (font.empty()) {
        std::printf("FAIL font %s did not read\n", LIBGUI_FONT_PATH);
        return 1;
    }

    uiconf::Hooks hooks;
    hooks.prepare = [&](LibguiUi* ui) { pass.prepareUi(ui); };
    hooks.release = [&](LibguiUi* ui) { pass.releaseUi(ui); };
    hooks.atlasUploads = [&] { return pass.atlasUploads(); };
    hooks.draw = [&](LibguiUi* ui, uint32_t w, uint32_t h, bool& drew) { return draw(device, pass, ui, w, h, drew); };
    const int scenes = uiconf::run(hooks, scales, font, g_failures);

    pass.shutdown();
    rhiWaitIdle(device);
    rhiDestroyDevice(device);
    const uint32_t errors = g_errors.load();
    std::printf("  %s  librhi reported no validation error (%u)\n", errors ? "FAIL" : "ok  ", errors);
    g_failures += errors != 0;
    if (!scenes) { std::printf("FAIL: no scenes ran\n"); return 1; }
    if (g_failures) {
        std::printf("\nlibrhi_ui_conformance_test: %d of %d check(s) FAILED\n", g_failures, scenes);
        return 1;
    }
    std::printf("\nlibrhi_ui_conformance_test: %d scenes ALL PASS\n", scenes);
    return 0;
}
