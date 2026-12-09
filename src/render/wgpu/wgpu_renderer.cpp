// wgpu_renderer.cpp — the wgpu renderer's device, frame and read-back.
// See wgpu_renderer.h for what it draws today and what it does not yet.
#include "render/wgpu/wgpu_renderer.h"

#include <cstring>
#include <string_view>

#include <assetlib/shader_asset.h>
#include <webgpu.h>
#include <wgpu.h>

#include "core/logger.h"
#include "render/wgpu/wgpu_surface.h"

namespace {

// The triangle, one vertex index each, no buffers and no bindings: it says
// nothing yet about how the engine hands data to wgpu (that is the forward
// pipeline's port). shaders/triangle.slang, compiled to WGSL as the engine
// builds (cmake/EngineSlang.cmake); a cooked shader can replace it (useShader).
#include "wgpu/triangle_wgsl.h"

constexpr WGPUTextureFormat kOffscreenFormat = WGPUTextureFormat_BGRA8Unorm;

WGPUStringView sv(const char* s) { return WGPUStringView{s, WGPU_STRLEN}; }
std::string str(WGPUStringView v) {
    if (!v.data) return {};
    return v.length == WGPU_STRLEN ? std::string(v.data) : std::string(v.data, v.length);
}

// Copied rows start 256 bytes apart: WebGPU's rule for texture-to-buffer copies.
uint32_t rowPitch(uint32_t width) { return (width * 4u + 255u) & ~255u; }

}  // namespace

struct WgpuRenderer::Gpu {
    WGPUInstance instance = nullptr;
    WGPUSurface surface = nullptr;        // a window's; null when drawing offscreen
    WGPUAdapter adapter = nullptr;
    WGPUDevice device = nullptr;
    WGPUQueue queue = nullptr;
    WGPURenderPipeline triangle = nullptr;
    WGPUTextureFormat format = WGPUTextureFormat_Undefined;
    bool surfaceCopies = false;           // the window's frames can be read back
    WGPUPresentMode presentMode = WGPUPresentMode_Fifo;
    WGPUTexture offscreen = nullptr;      // the target when there is no window
    WGPUTextureView offscreenView = nullptr;

    // Offscreen, nothing paces the frames as a surface's acquire does: the
    // last two submissions, the older waited for before a third is recorded.
    WGPUSubmissionIndex inFlight[2] = {0, 0};
    bool inFlightSet[2] = {false, false};
    uint32_t frameIndex = 0;

    // Read-back (the `capture` shape): asked for by readPixels, copied by the
    // next frame(), mapped when the GPU is done with it.
    WGPUBuffer readback = nullptr;
    uint64_t readbackBytes = 0;
    bool captureWanted = false;
    bool mapPending = false;              // copied, its map not yet answered
    std::atomic<int> mapStatus{0};        // 0 waiting, 1 mapped, -1 failed
    // wgpu's validation errors and a lost device, counted (and logged), so a
    // test fails on one instead of reading a log.
    std::atomic<uint32_t> errors{0};
    uint32_t captureW = 0, captureH = 0;

    WGPUShaderModule module(const char* wgsl, size_t len, const char* label) {
        WGPUShaderSourceWGSL src = WGPU_SHADER_SOURCE_WGSL_INIT;
        src.code = WGPUStringView{wgsl, len};
        WGPUShaderModuleDescriptor smd = WGPU_SHADER_MODULE_DESCRIPTOR_INIT;
        smd.nextInChain = &src.chain;
        smd.label = sv(label);
        return wgpuDeviceCreateShaderModule(device, &smd);
    }

    // A pipeline drawing into this renderer's target from WGSL, one module per
    // stage. Null with `why`.
    WGPURenderPipeline makePipeline(std::string_view vsWgsl, const std::string& vsEntry,
                                    std::string_view fsWgsl, const std::string& fsEntry,
                                    const std::string& name, std::string& why) {
        const std::string label = "forward-wgpu " + name;
        const uint32_t errorsBefore = errors.load();
        WGPUShaderModule vs = module(vsWgsl.data(), vsWgsl.size(), label.c_str());
        WGPUShaderModule fsm = module(fsWgsl.data(), fsWgsl.size(), label.c_str());
        if (!vs || !fsm) {
            if (vs) wgpuShaderModuleRelease(vs);
            if (fsm) wgpuShaderModuleRelease(fsm);
            why = "the " + name + " shader did not compile";
            return nullptr;
        }
        WGPUColorTargetState target = WGPU_COLOR_TARGET_STATE_INIT;
        target.format = format;
        WGPUFragmentState fs = WGPU_FRAGMENT_STATE_INIT;
        fs.module = fsm;
        fs.entryPoint = WGPUStringView{fsEntry.data(), fsEntry.size()};
        fs.targetCount = 1;
        fs.targets = &target;
        WGPURenderPipelineDescriptor pd = WGPU_RENDER_PIPELINE_DESCRIPTOR_INIT;
        pd.label = sv(label.c_str());
        pd.vertex.module = vs;
        pd.vertex.entryPoint = WGPUStringView{vsEntry.data(), vsEntry.size()};
        pd.fragment = &fs;
        WGPURenderPipeline p = wgpuDeviceCreateRenderPipeline(device, &pd);
        wgpuShaderModuleRelease(vs);
        wgpuShaderModuleRelease(fsm);
        // wgpu hands back a pipeline object even for WGSL it rejected, and
        // reports the rejection as an uncaptured error: that is the failure.
        if (p && errors.load() != errorsBefore) {
            wgpuRenderPipelineRelease(p);
            p = nullptr;
        }
        if (!p) why = "the " + name + " pipeline could not be made (see wgpu's error above)";
        return p;
    }

    void configure(uint32_t w, uint32_t h) {
        WGPUSurfaceConfiguration c = WGPU_SURFACE_CONFIGURATION_INIT;
        c.device = device;
        c.format = format;
        c.usage = WGPUTextureUsage_RenderAttachment | (surfaceCopies ? WGPUTextureUsage_CopySrc : 0);
        c.width = w;
        c.height = h;
        c.presentMode = presentMode;
        c.alphaMode = WGPUCompositeAlphaMode_Auto;
        wgpuSurfaceConfigure(surface, &c);
    }
};

WgpuRenderer::WgpuRenderer() = default;
WgpuRenderer::~WgpuRenderer() { shutdown(); }

uint32_t WgpuRenderer::gpuErrors() const { return m_gpu ? m_gpu->errors.load() : m_errorsAtShutdown; }

bool WgpuRenderer::init(void* nwh, int width, int height, flecs::world&, AssetRegistry&,
                        TextureRegistry&, MaterialRegistry&, SkeletonRegistry&) {
    auto fail = [&](std::string why) {
        m_initError = "forward-wgpu: " + why;
        LOG_ERROR("Renderer", "%s", m_initError.c_str());
        shutdown();
        return false;
    };
    m_gpu = std::make_unique<Gpu>();
    Gpu& g = *m_gpu;

    g.instance = wgpuCreateInstance(nullptr);
    if (!g.instance) return fail("no wgpu instance");

    if (nwh) {
        const wgpusurf::Surface s = wgpusurf::attach(nwh);
        if (!s.layer) return fail("the window has no surface wgpu can present into");
        m_width = s.width ? s.width : uint32_t(width > 0 ? width : 1);
        m_height = s.height ? s.height : uint32_t(height > 0 ? height : 1);
        WGPUSurfaceSourceMetalLayer src = WGPU_SURFACE_SOURCE_METAL_LAYER_INIT;
        src.layer = s.layer;
        WGPUSurfaceDescriptor sd = WGPU_SURFACE_DESCRIPTOR_INIT;
        sd.nextInChain = &src.chain;
        g.surface = wgpuInstanceCreateSurface(g.instance, &sd);
        if (!g.surface) return fail("the surface could not be made");
    } else {
        m_width = uint32_t(width > 0 ? width : 1);
        m_height = uint32_t(height > 0 ? height : 1);
    }

    // Adapter, then device. wgpu-native answers both before the call returns;
    // events are processed a few times in case a later version does not.
    struct Ask { bool done = false; std::string error; void* out = nullptr; };
    Ask a;
    WGPURequestAdapterOptions ao = WGPU_REQUEST_ADAPTER_OPTIONS_INIT;
    ao.compatibleSurface = g.surface;
    ao.powerPreference = WGPUPowerPreference_HighPerformance;
    WGPURequestAdapterCallbackInfo aci = WGPU_REQUEST_ADAPTER_CALLBACK_INFO_INIT;
    aci.mode = WGPUCallbackMode_AllowSpontaneous;
    aci.callback = [](WGPURequestAdapterStatus status, WGPUAdapter adapter, WGPUStringView msg, void* u, void*) {
        auto* ask = static_cast<Ask*>(u);
        ask->done = true;
        if (status == WGPURequestAdapterStatus_Success) ask->out = adapter;
        else ask->error = str(msg);
    };
    aci.userdata1 = &a;
    wgpuInstanceRequestAdapter(g.instance, &ao, aci);
    for (int i = 0; i < 100 && !a.done; ++i) wgpuInstanceProcessEvents(g.instance);
    if (!a.out) return fail("no GPU adapter" + (a.error.empty() ? std::string() : ": " + a.error));
    g.adapter = static_cast<WGPUAdapter>(a.out);

    Ask d;
    WGPUDeviceDescriptor dd = WGPU_DEVICE_DESCRIPTOR_INIT;
    dd.label = sv("forward-wgpu");
    dd.uncapturedErrorCallbackInfo.userdata1 = &g.errors;
    dd.uncapturedErrorCallbackInfo.callback = [](WGPUDevice const*, WGPUErrorType type, WGPUStringView msg, void* u, void*) {
        static_cast<std::atomic<uint32_t>*>(u)->fetch_add(1);
        LOG_ERROR("Renderer", "forward-wgpu: wgpu error %d: %s", int(type), str(msg).c_str());
    };
    dd.deviceLostCallbackInfo.mode = WGPUCallbackMode_AllowSpontaneous;
    dd.deviceLostCallbackInfo.userdata1 = &g.errors;
    dd.deviceLostCallbackInfo.callback = [](WGPUDevice const*, WGPUDeviceLostReason reason, WGPUStringView msg, void* u, void*) {
        if (reason == WGPUDeviceLostReason_Destroyed || reason == WGPUDeviceLostReason_CallbackCancelled) return;
        static_cast<std::atomic<uint32_t>*>(u)->fetch_add(1);
        LOG_ERROR("Renderer", "forward-wgpu: device lost (%d): %s", int(reason), str(msg).c_str());
    };
    WGPURequestDeviceCallbackInfo dci = WGPU_REQUEST_DEVICE_CALLBACK_INFO_INIT;
    dci.mode = WGPUCallbackMode_AllowSpontaneous;
    dci.callback = [](WGPURequestDeviceStatus status, WGPUDevice device, WGPUStringView msg, void* u, void*) {
        auto* ask = static_cast<Ask*>(u);
        ask->done = true;
        if (status == WGPURequestDeviceStatus_Success) ask->out = device;
        else ask->error = str(msg);
    };
    dci.userdata1 = &d;
    wgpuAdapterRequestDevice(g.adapter, &dd, dci);
    for (int i = 0; i < 100 && !d.done; ++i) wgpuInstanceProcessEvents(g.instance);
    if (!d.out) return fail("no GPU device" + (d.error.empty() ? std::string() : ": " + d.error));
    g.device = static_cast<WGPUDevice>(d.out);
    g.queue = wgpuDeviceGetQueue(g.device);

    if (g.surface) {
        WGPUSurfaceCapabilities caps = WGPU_SURFACE_CAPABILITIES_INIT;
        if (wgpuSurfaceGetCapabilities(g.surface, g.adapter, &caps) != WGPUStatus_Success || !caps.formatCount)
            return fail("the surface reports no formats");
        // BGRA8Unorm where offered, as the offscreen target: the same bytes
        // either way, and the colour stays as the shader wrote it.
        g.format = caps.formats[0];
        for (size_t i = 0; i < caps.formatCount; ++i)
            if (caps.formats[i] == WGPUTextureFormat_BGRA8Unorm) g.format = WGPUTextureFormat_BGRA8Unorm;
        g.surfaceCopies = (caps.usages & WGPUTextureUsage_CopySrc) != 0;
        g.presentMode = WGPUPresentMode_Fifo;   // every surface has it
        if (!m_vsync)
            for (size_t i = 0; i < caps.presentModeCount; ++i)
                if (caps.presentModes[i] == WGPUPresentMode_Immediate) g.presentMode = WGPUPresentMode_Immediate;
        wgpuSurfaceCapabilitiesFreeMembers(caps);
        g.configure(m_width, m_height);
    } else {
        g.format = kOffscreenFormat;
        WGPUTextureDescriptor td = WGPU_TEXTURE_DESCRIPTOR_INIT;
        td.label = sv("forward-wgpu offscreen");
        td.usage = WGPUTextureUsage_RenderAttachment | WGPUTextureUsage_CopySrc;
        td.size = {m_width, m_height, 1};
        td.format = kOffscreenFormat;
        g.offscreen = wgpuDeviceCreateTexture(g.device, &td);
        if (!g.offscreen) return fail("the offscreen target could not be made");
        g.offscreenView = wgpuTextureCreateView(g.offscreen, nullptr);
    }

    std::string why;
    g.triangle = g.makePipeline(kTriangleWgsl, "vsMain", kTriangleWgsl, "fsMain", "triangle", why);
    if (!g.triangle) return fail(why);

    WGPUAdapterInfo info = WGPU_ADAPTER_INFO_INIT;
    wgpuAdapterGetInfo(g.adapter, &info);
    LOG_INFO("Renderer", "forward-wgpu: wgpu-native %08x, %s (backend %d), %ux%u, %s",
             wgpuGetVersion(), str(info.device).c_str(), int(info.backendType), m_width, m_height,
             g.surface ? "presenting to the window" : "offscreen");
    wgpuAdapterInfoFreeMembers(info);
    return true;
}

void WgpuRenderer::shutdown() {
    if (!m_gpu) return;
    Gpu& g = *m_gpu;
    if (g.device) wgpuDevicePoll(g.device, true, nullptr);   // the GPU done with everything
    if (g.readback) {
        if (g.mapStatus.load() == 1) wgpuBufferUnmap(g.readback);
        wgpuBufferRelease(g.readback);
    }
    if (g.triangle) wgpuRenderPipelineRelease(g.triangle);
    if (g.offscreenView) wgpuTextureViewRelease(g.offscreenView);
    if (g.offscreen) wgpuTextureRelease(g.offscreen);
    if (g.surface) {
        if (g.device) wgpuSurfaceUnconfigure(g.surface);
        wgpuSurfaceRelease(g.surface);
    }
    if (g.queue) wgpuQueueRelease(g.queue);
    if (g.device) wgpuDeviceRelease(g.device);
    if (g.adapter) wgpuAdapterRelease(g.adapter);
    if (g.instance) wgpuInstanceRelease(g.instance);
    m_errorsAtShutdown = g.errors.load();   // shutdown's own errors included
    m_gpu.reset();
}

void WgpuRenderer::resize(int w, int h) {
    if (!m_gpu || !m_gpu->device || w <= 0 || h <= 0) return;
    if (uint32_t(w) == m_width && uint32_t(h) == m_height) return;
    // An offscreen target keeps the size init gave it: nothing resizes a
    // window that is not there.
    if (!m_gpu->surface) return;
    m_width = uint32_t(w);
    m_height = uint32_t(h);
    m_gpu->configure(m_width, m_height);
}

void WgpuRenderer::renderToBackbuffer(const float[16], const float[16], const float clear[4],
                                      flecs::world*) {
    if (clear) std::memcpy(m_clear, clear, sizeof m_clear);
}

void WgpuRenderer::frame() {
    if (!m_gpu || !m_gpu->device) { endFrame(); return; }
    Gpu& g = *m_gpu;

    WGPUTexture targetTex = nullptr;
    WGPUTextureView view = nullptr;
    WGPUSurfaceTexture st = WGPU_SURFACE_TEXTURE_INIT;
    if (g.surface) {
        wgpuSurfaceGetCurrentTexture(g.surface, &st);
        if (st.status != WGPUSurfaceGetCurrentTextureStatus_SuccessOptimal &&
            st.status != WGPUSurfaceGetCurrentTextureStatus_SuccessSuboptimal) {
            if (st.texture) wgpuTextureRelease(st.texture);
            // Outdated or lost (the window changed): configured again, and the
            // next frame draws. A timeout draws nothing this frame.
            if (st.status == WGPUSurfaceGetCurrentTextureStatus_Outdated ||
                st.status == WGPUSurfaceGetCurrentTextureStatus_Lost)
                g.configure(m_width, m_height);
            endFrame();
            return;
        }
        targetTex = st.texture;
        view = wgpuTextureCreateView(targetTex, nullptr);
    } else {
        const uint32_t slot = g.frameIndex % 2;
        if (g.inFlightSet[slot]) wgpuDevicePoll(g.device, true, &g.inFlight[slot]);
        targetTex = g.offscreen;
        view = g.offscreenView;
    }
    const uint32_t w = wgpuTextureGetWidth(targetTex), h = wgpuTextureGetHeight(targetTex);

    WGPUCommandEncoder enc = wgpuDeviceCreateCommandEncoder(g.device, nullptr);
    WGPURenderPassColorAttachment ca = WGPU_RENDER_PASS_COLOR_ATTACHMENT_INIT;
    ca.view = view;
    ca.loadOp = WGPULoadOp_Clear;
    ca.storeOp = WGPUStoreOp_Store;
    ca.clearValue = {m_clear[0], m_clear[1], m_clear[2], m_clear[3]};
    WGPURenderPassDescriptor rp = WGPU_RENDER_PASS_DESCRIPTOR_INIT;
    rp.colorAttachmentCount = 1;
    rp.colorAttachments = &ca;
    WGPURenderPassEncoder pass = wgpuCommandEncoderBeginRenderPass(enc, &rp);
    wgpuRenderPassEncoderSetPipeline(pass, g.triangle);
    wgpuRenderPassEncoderDraw(pass, 3, 1, 0, 0);
    wgpuRenderPassEncoderEnd(pass);
    wgpuRenderPassEncoderRelease(pass);

    // A capture asked for, and the read-back buffer free: the copy goes in
    // this frame.
    const bool canCopy = g.surface ? g.surfaceCopies : true;
    bool copying = false;
    if (g.captureWanted && !g.mapPending && canCopy && w && h) {
        const uint64_t need = uint64_t(rowPitch(w)) * h;
        if (g.readback && g.readbackBytes < need) { wgpuBufferRelease(g.readback); g.readback = nullptr; }
        if (!g.readback) {
            WGPUBufferDescriptor bd = WGPU_BUFFER_DESCRIPTOR_INIT;
            bd.label = sv("forward-wgpu read-back");
            bd.usage = WGPUBufferUsage_MapRead | WGPUBufferUsage_CopyDst;
            bd.size = need;
            g.readback = wgpuDeviceCreateBuffer(g.device, &bd);
            g.readbackBytes = g.readback ? need : 0;
        }
        if (g.readback) {
            WGPUTexelCopyTextureInfo src = WGPU_TEXEL_COPY_TEXTURE_INFO_INIT;
            src.texture = targetTex;
            WGPUTexelCopyBufferInfo dst = WGPU_TEXEL_COPY_BUFFER_INFO_INIT;
            dst.buffer = g.readback;
            dst.layout.bytesPerRow = rowPitch(w);
            dst.layout.rowsPerImage = h;
            const WGPUExtent3D extent{w, h, 1};
            wgpuCommandEncoderCopyTextureToBuffer(enc, &src, &dst, &extent);
            copying = true;
        }
    }

    WGPUCommandBuffer cmd = wgpuCommandEncoderFinish(enc, nullptr);
    wgpuCommandEncoderRelease(enc);
    const WGPUSubmissionIndex idx = wgpuQueueSubmitForIndex(g.queue, 1, &cmd);
    wgpuCommandBufferRelease(cmd);

    if (copying) {
        g.captureWanted = false;
        g.mapPending = true;
        g.mapStatus.store(0);
        g.captureW = w;
        g.captureH = h;
        WGPUBufferMapCallbackInfo mci = WGPU_BUFFER_MAP_CALLBACK_INFO_INIT;
        mci.mode = WGPUCallbackMode_AllowSpontaneous;
        mci.callback = [](WGPUMapAsyncStatus status, WGPUStringView, void* u, void*) {
            static_cast<std::atomic<int>*>(u)->store(status == WGPUMapAsyncStatus_Success ? 1 : -1);
        };
        mci.userdata1 = &g.mapStatus;
        wgpuBufferMapAsync(g.readback, WGPUMapMode_Read, 0, size_t(uint64_t(rowPitch(w)) * h), mci);
    }

    if (g.surface) {
        wgpuSurfacePresent(g.surface);
        wgpuTextureViewRelease(view);
        wgpuTextureRelease(targetTex);
    } else {
        const uint32_t slot = g.frameIndex++ % 2;
        g.inFlight[slot] = idx;
        g.inFlightSet[slot] = true;
    }
    endFrame();
}

EngResult WgpuRenderer::readPixels(DisplayView view, void* rgba8, uint64_t* size) {
    if (!size) return ENG_ERROR_INVALID_ARGUMENT;
    if (!m_gpu || !m_gpu->device) return ENG_ERROR_UNSUPPORTED;
    Gpu& g = *m_gpu;
    const DisplayView drawn = g.surface ? DisplayView::Backbuffer : DisplayView::Scene;
    if (view != drawn || (g.surface && !g.surfaceCopies)) return ENG_ERROR_UNSUPPORTED;

    const uint64_t need = uint64_t(m_width) * m_height * 4;
    if (!rgba8 || *size < need) { *size = need; return ENG_ERROR_BUFFER_TOO_SMALL; }
    *size = need;

    if (g.mapPending) {
        wgpuDevicePoll(g.device, false, nullptr);   // runs the map's callback when the GPU is done
        const int st = g.mapStatus.load();
        if (st == 0) return ENG_NOT_READY;
        g.mapPending = false;
        if (st == -1) g.mapStatus.store(0);
        if (st == 1) {
            const bool sameSize = g.captureW == m_width && g.captureH == m_height;
            if (sameSize) {
                const auto* src = static_cast<const unsigned char*>(
                    wgpuBufferGetConstMappedRange(g.readback, 0, size_t(uint64_t(rowPitch(m_width)) * m_height)));
                auto* dst = static_cast<unsigned char*>(rgba8);
                const uint32_t pitch = rowPitch(m_width);
                const bool bgra = g.format == WGPUTextureFormat_BGRA8Unorm ||
                                  g.format == WGPUTextureFormat_BGRA8UnormSrgb;
                for (uint32_t y = 0; y < m_height && src; ++y) {
                    const unsigned char* s = src + uint64_t(y) * pitch;
                    unsigned char* d = dst + uint64_t(y) * m_width * 4;
                    for (uint32_t x = 0; x < m_width; ++x) {
                        d[4 * x + 0] = s[4 * x + (bgra ? 2 : 0)];
                        d[4 * x + 1] = s[4 * x + 1];
                        d[4 * x + 2] = s[4 * x + (bgra ? 0 : 2)];
                        d[4 * x + 3] = s[4 * x + 3];
                    }
                }
                wgpuBufferUnmap(g.readback);
                g.mapStatus.store(0);
                if (src) return ENG_OK;
            } else {
                wgpuBufferUnmap(g.readback);   // a frame of another size answers nothing
                g.mapStatus.store(0);
            }
        }
    }
    // Not yet: the next frame() copies what it draws.
    g.captureWanted = true;
    return ENG_NOT_READY;
}

bool WgpuRenderer::useShader(const assetlib::ShaderAsset& sh, std::string* why) {
    auto refuse = [&](std::string w) {
        LOG_ERROR("Renderer", "forward-wgpu: %s", w.c_str());
        if (why) *why = std::move(w);
        return false;
    };
    // G3: another renderer's bytes are refused by that renderer's name, never
    // handed to wgpu to fail somewhere inside it.
    if (sh.renderer != "wgpu")
        return refuse("shader \"" + sh.name + "\" was cooked for "
                      + (sh.renderer.empty() ? std::string("no renderer") : sh.renderer)
                      + ", not for wgpu: cook it from Slang for this renderer");
    const assetlib::ShaderVariant* v = sh.find(0, assetlib::kProfileWgsl);
    if (!v) return refuse("shader \"" + sh.name + "\" has no WGSL variant for feature mask 0");
    if (!m_gpu || !m_gpu->device) return refuse("useShader before init");
    Gpu& g = *m_gpu;
    const char* blob = reinterpret_cast<const char*>(sh.blob.data());
    std::string w;
    WGPURenderPipeline p = g.makePipeline({blob + v->vsOffset, v->vsSize}, sh.vsEntry,
                                          {blob + v->fsOffset, v->fsSize}, sh.fsEntry, sh.name, w);
    if (!p) return refuse("shader \"" + sh.name + "\": " + w);
    if (g.triangle) wgpuRenderPipelineRelease(g.triangle);
    g.triangle = p;
    return true;
}
