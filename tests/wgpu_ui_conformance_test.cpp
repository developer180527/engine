// ── wgpu_ui_conformance_test — the wgpu port draws what libgui draws (WO-148) ─
//
// libgui_bgfx_conformance_test's method for the wgpu renderer's UI pass
// (render/wgpu/wgpu_ui.h): each of libgui's conformance scenes that needs no
// input, at three scales, drawn on this machine's GPU through wgpu, read back
// and compared with libgui's CPU reference at libgui's own parity limits.
// Also each scene cut into chunks of 64 vertices (each chunk's indices count
// from its first vertex: the base vertex), two windows with their own fonts
// through one pass, a Ui given new glyphs after its first frame (the atlas
// page written again), and a Ui the pass never saw, refused.
//
// No wgpu adapter: exit 77, reported as skipped.
#include "render/wgpu/wgpu_ui.h"

#include <libgui.h>
#include <webgpu.h>
#include <wgpu.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

namespace {

int g_failures = 0;
constexpr int kLoose = 3;               // libgui's parity limits (crates/libgui_wgpu/tests/parity.rs)
constexpr double kWrongShare = 0.002;
constexpr uint32_t kSmallChunk = 64;
constexpr int kSkip = 77;

struct Device {
    WGPUInstance instance = nullptr;
    WGPUAdapter adapter = nullptr;
    WGPUDevice device = nullptr;
    WGPUQueue queue = nullptr;
    uint32_t errors = 0;
    bool open() {
        instance = wgpuCreateInstance(nullptr);
        if (!instance) return false;
        struct Ask { bool done = false; void* out = nullptr; } a, d;
        WGPURequestAdapterOptions ao = WGPU_REQUEST_ADAPTER_OPTIONS_INIT;
        WGPURequestAdapterCallbackInfo aci = WGPU_REQUEST_ADAPTER_CALLBACK_INFO_INIT;
        aci.mode = WGPUCallbackMode_AllowSpontaneous;
        aci.callback = [](WGPURequestAdapterStatus s, WGPUAdapter ad, WGPUStringView, void* u, void*) {
            static_cast<Ask*>(u)->done = true;
            if (s == WGPURequestAdapterStatus_Success) static_cast<Ask*>(u)->out = ad;
        };
        aci.userdata1 = &a;
        wgpuInstanceRequestAdapter(instance, &ao, aci);
        for (int i = 0; i < 100 && !a.done; ++i) wgpuInstanceProcessEvents(instance);
        if (!a.out) return false;
        adapter = static_cast<WGPUAdapter>(a.out);
        WGPUDeviceDescriptor dd = WGPU_DEVICE_DESCRIPTOR_INIT;
        dd.uncapturedErrorCallbackInfo.userdata1 = &errors;
        dd.uncapturedErrorCallbackInfo.callback = [](WGPUDevice const*, WGPUErrorType, WGPUStringView msg, void* u, void*) {
            ++*static_cast<uint32_t*>(u);
            std::printf("  wgpu error: %.*s\n", int(msg.length == WGPU_STRLEN ? std::strlen(msg.data) : msg.length), msg.data);
        };
        WGPURequestDeviceCallbackInfo dci = WGPU_REQUEST_DEVICE_CALLBACK_INFO_INIT;
        dci.mode = WGPUCallbackMode_AllowSpontaneous;
        dci.callback = [](WGPURequestDeviceStatus s, WGPUDevice dev, WGPUStringView, void* u, void*) {
            static_cast<Ask*>(u)->done = true;
            if (s == WGPURequestDeviceStatus_Success) static_cast<Ask*>(u)->out = dev;
        };
        dci.userdata1 = &d;
        wgpuAdapterRequestDevice(adapter, &dd, dci);
        for (int i = 0; i < 100 && !d.done; ++i) wgpuInstanceProcessEvents(instance);
        if (!d.out) return false;
        device = static_cast<WGPUDevice>(d.out);
        queue = wgpuDeviceGetQueue(device);
        return true;
    }
    void close() {
        if (queue) wgpuQueueRelease(queue);
        if (device) wgpuDeviceRelease(device);
        if (adapter) wgpuAdapterRelease(adapter);
        if (instance) wgpuInstanceRelease(instance);
    }
};

// Draws ui's finished frame into a w x h RGBA8 target cleared to libgui's
// clear colour (premultiplied, as the reference starts) and reads it back.
std::vector<uint8_t> draw(Device& dev, wgpuui::UiPass& pass, LibguiUi* ui, uint32_t w, uint32_t h, bool& drew) {
    WGPUTextureDescriptor td = WGPU_TEXTURE_DESCRIPTOR_INIT;
    td.usage = WGPUTextureUsage_RenderAttachment | WGPUTextureUsage_CopySrc;
    td.size = {w, h, 1};
    td.format = WGPUTextureFormat_RGBA8Unorm;
    WGPUTexture tex = wgpuDeviceCreateTexture(dev.device, &td);
    WGPUTextureView view = wgpuTextureCreateView(tex, nullptr);
    const uint32_t pitch = (w * 4 + 255) / 256 * 256;
    WGPUBufferDescriptor bd = WGPU_BUFFER_DESCRIPTOR_INIT;
    bd.usage = WGPUBufferUsage_MapRead | WGPUBufferUsage_CopyDst;
    bd.size = uint64_t(pitch) * h;
    WGPUBuffer rb = wgpuDeviceCreateBuffer(dev.device, &bd);

    LibguiColor cc{};
    libgui_frame_clear_color(ui, &cc);
    const float clear[4] = {cc.r * cc.a, cc.g * cc.a, cc.b * cc.a, cc.a};
    WGPUCommandEncoder enc = wgpuDeviceCreateCommandEncoder(dev.device, nullptr);
    pass.beginFrame();
    drew = pass.encode(enc, ui, view, WGPUTextureFormat_RGBA8Unorm, w, h, clear, wgpuui::UiPass::Output::Screen);
    WGPUTexelCopyTextureInfo src = WGPU_TEXEL_COPY_TEXTURE_INFO_INIT;
    src.texture = tex;
    WGPUTexelCopyBufferInfo dst = WGPU_TEXEL_COPY_BUFFER_INFO_INIT;
    dst.buffer = rb;
    dst.layout.bytesPerRow = pitch;
    dst.layout.rowsPerImage = h;
    const WGPUExtent3D extent{w, h, 1};
    wgpuCommandEncoderCopyTextureToBuffer(enc, &src, &dst, &extent);
    WGPUCommandBuffer cmd = wgpuCommandEncoderFinish(enc, nullptr);
    wgpuQueueSubmit(dev.queue, 1, &cmd);
    wgpuCommandBufferRelease(cmd);
    wgpuCommandEncoderRelease(enc);

    int status = 0;
    WGPUBufferMapCallbackInfo mci = WGPU_BUFFER_MAP_CALLBACK_INFO_INIT;
    mci.mode = WGPUCallbackMode_AllowSpontaneous;
    mci.callback = [](WGPUMapAsyncStatus s, WGPUStringView, void* u, void*) {
        *static_cast<int*>(u) = s == WGPUMapAsyncStatus_Success ? 1 : -1;
    };
    mci.userdata1 = &status;
    wgpuBufferMapAsync(rb, WGPUMapMode_Read, 0, size_t(bd.size), mci);
    while (status == 0) wgpuDevicePoll(dev.device, true, nullptr);
    std::vector<uint8_t> got(size_t(w) * h * 4);
    if (status == 1) {
        const auto* p = static_cast<const uint8_t*>(wgpuBufferGetConstMappedRange(rb, 0, size_t(bd.size)));
        for (uint32_t y = 0; y < h; ++y) std::memcpy(&got[size_t(y) * w * 4], p + size_t(y) * pitch, size_t(w) * 4);
        wgpuBufferUnmap(rb);
    }
    wgpuBufferRelease(rb);
    wgpuTextureViewRelease(view);
    wgpuTextureRelease(tex);
    return got;
}

bool drawAndCompare(Device& dev, wgpuui::UiPass& pass, LibguiUi* ui, const std::string& name) {
    uint32_t rw = 0, rh = 0;
    const uint8_t* want = libgui_reference_pixels(ui, &rw, &rh);
    if (!want || !rw || !rh) {
        std::printf("  FAIL  %-36s no reference pixels\n", name.c_str());
        return false;
    }
    bool drew = false;
    const std::vector<uint8_t> got = draw(dev, pass, ui, rw, rh, drew);
    if (!drew) {
        std::printf("  FAIL  %-36s encode() refused the Ui\n", name.c_str());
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

}  // namespace

int main(int argc, char** argv) {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    std::vector<float> scales = {1.0f, 1.5f, 2.0f};
    if (argc > 1) scales = {float(std::atof(argv[1]))};
    std::printf("wgpu_ui_conformance_test: the wgpu port vs libgui's reference\n");
    Device dev;
    if (!dev.open()) {
        std::printf("  skip  no wgpu adapter here\n");
        dev.close();
        return kSkip;
    }
    wgpuui::UiPass pass;
    std::string error;
    if (!pass.init(dev.device, dev.queue, error)) {
        std::printf("FAIL UI pass init: %s\n", error.c_str());
        dev.close();
        return 1;
    }
    std::ifstream f(LIBGUI_FONT_PATH, std::ios::binary);
    std::vector<uint8_t> font((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    if (font.empty()) {
        std::printf("FAIL font %s did not read\n", LIBGUI_FONT_PATH);
        return 1;
    }

    int scenes = 0;
    for (const float scale : scales)
        for (uint32_t s = 0; s < libgui_conformance_scene_count(); ++s) {
            if (libgui_conformance_scene_needs_input(s)) continue;
            float w = 0, h = 0;
            libgui_conformance_scene_size(s, &w, &h);
            for (int chunked = 0; chunked < (scale == scales[0] ? 2 : 1); ++chunked) {
                char name[96];
                std::snprintf(name, sizeof name, "%4.2gx %s%s", scale, libgui_conformance_scene_name(s),
                              chunked ? " (chunked)" : "");
                LibguiUi* ui = libgui_ui_new(font.data(), font.size());
                pass.prepareUi(ui);
                if (chunked) libgui_set_mesh_limits(ui, kSmallChunk, 0);
                libgui_enable_reference_render(ui, 1);
                for (int k = 0; k < 2; ++k) {   // layout settles on the second
                    libgui_begin_frame(ui, w, h, scale, 1.0f);
                    libgui_conformance_build(ui, s);
                    libgui_end_frame(ui);
                }
                uint64_t chunks = 0;
                libgui_mesh_chunks(ui, &chunks);
                if (chunked && chunks < 2) {
                    std::printf("  skip  %-36s one chunk only\n", name);
                } else {
                    if (!drawAndCompare(dev, pass, ui, name)) ++g_failures;
                    ++scenes;
                }
                pass.releaseUi(ui);
                libgui_ui_free(ui);
            }
        }

    // Two windows with their own fonts through one pass: both atlases reach
    // the same version with different glyphs.
    {
        LibguiUi* a = libgui_ui_new(font.data(), font.size());
        LibguiUi* b = libgui_ui_new(font.data(), font.size());
        pass.prepareUi(a);
        pass.prepareUi(b);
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
        if (!drawAndCompare(dev, pass, a, "window A \"Scene\"")) ++g_failures;
        if (!drawAndCompare(dev, pass, b, "window B \"Asset\", same pass")) ++g_failures;
        scenes += 2;
        pass.releaseUi(a);
        pass.releaseUi(b);
        libgui_ui_free(a);
        libgui_ui_free(b);
    }

    // One Ui drawn, then given text whose glyphs are not in its atlas yet:
    // the page's version moves and the second frame must be drawn from the
    // page written again, not the first frame's.
    {
        LibguiUi* ui = libgui_ui_new(font.data(), font.size());
        pass.prepareUi(ui);
        libgui_enable_reference_render(ui, 1);
        auto label = [&](const char* text) {
            for (int k = 0; k < 2; ++k) {
                libgui_begin_frame(ui, 200.0f, 40.0f, 2.0f, 1.0f);
                libgui_label(ui, text);
                libgui_end_frame(ui);
            }
        };
        label("ab");
        if (!drawAndCompare(dev, pass, ui, "\"ab\"")) ++g_failures;
        const uint32_t uploads = pass.atlasUploads();
        label("xyzQW");
        if (!drawAndCompare(dev, pass, ui, "then \"xyzQW\", new glyphs")) ++g_failures;
        std::printf("  %s  the atlas page was written again (%u uploads)\n",
                    pass.atlasUploads() > uploads ? "ok  " : "FAIL", pass.atlasUploads() - uploads);
        g_failures += pass.atlasUploads() <= uploads;
        scenes += 2;
        pass.releaseUi(ui);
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
        draw(dev, pass, stray, 64, 64, drew);
        std::printf("  %s  a Ui prepareUi never saw is refused\n", drew ? "FAIL" : "ok  ");
        g_failures += drew;
        libgui_ui_free(stray);
    }

    std::printf("  %s  wgpu reported no validation error (%u)\n", dev.errors ? "FAIL" : "ok  ", dev.errors);
    g_failures += dev.errors != 0;
    pass.shutdown();
    dev.close();
    if (!scenes) { std::printf("FAIL: no scenes ran\n"); return 1; }
    if (g_failures) {
        std::printf("\nwgpu_ui_conformance_test: %d of %d check(s) FAILED\n", g_failures, scenes);
        return 1;
    }
    std::printf("\nwgpu_ui_conformance_test: %d scenes ALL PASS\n", scenes);
    return 0;
}
