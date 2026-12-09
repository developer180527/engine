// ── wgpu_ui_conformance_test — the wgpu port draws what libgui draws (WO-148) ─
//
// ui_conformance_scenes.h's cases for the wgpu renderer's UI pass
// (render/wgpu/wgpu_ui.h): libgui's conformance scenes drawn through wgpu,
// read back and compared with libgui's CPU reference.
//
// No wgpu adapter: exit 77, reported as skipped.
#include "render/wgpu/wgpu_ui.h"
#include "ui_conformance_scenes.h"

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

    float clear[4];
    uiconf::clearColour(ui, clear);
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

    uiconf::Hooks hooks;
    hooks.prepare = [&](LibguiUi* ui) { pass.prepareUi(ui); };
    hooks.release = [&](LibguiUi* ui) { pass.releaseUi(ui); };
    hooks.atlasUploads = [&] { return pass.atlasUploads(); };
    hooks.draw = [&](LibguiUi* ui, uint32_t w, uint32_t h, bool& drew) { return draw(dev, pass, ui, w, h, drew); };
    const int scenes = uiconf::run(hooks, scales, font, g_failures);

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
