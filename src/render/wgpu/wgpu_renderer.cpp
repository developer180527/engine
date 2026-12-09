// wgpu_renderer.cpp — the wgpu renderer's device, frame and read-back.
// See wgpu_renderer.h for what it draws today and what it does not yet.
#include "render/wgpu/wgpu_renderer.h"

#include <cstring>
#include <string_view>
#include <vector>

#include <assetlib/mesh_asset.h>
#include <assetlib/shader_asset.h>
#include <webgpu.h>
#include <wgpu.h>

#include "core/logger.h"
#include "render/material.h"
#include "render/texture.h"
#include "render/texture_registry.h"
#include "render/wgpu/wgpu_forward.h"
#include "render/wgpu/wgpu_gpu.h"
#include "render/wgpu/wgpu_surface.h"
#include "render/wgpu/wgpu_ui.h"
#if ENGINE_WITH_GAME_UI
#include <libgui.h>
#endif
#include "render/material_registry.h"

#include <algorithm>
#include <cmath>
#include <unordered_map>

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

// The semantic a cooked attribute is read by: how a refusal names it.
const char* semanticOf(uint32_t attribute) {
    for (const auto& a : assetlib::kVertexAttributes)
        if (a.flag == attribute) return a.semantic;
    return "?";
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
    // The one program it draws until the passes are ported: the built-in
    // triangle, or a cooked shader (useShader). Its bind group layout is the
    // shader's bindings; its bind group, the textures named for them.
    struct Program {
        std::string name;
        WGPURenderPipeline pipeline = nullptr;
        WGPUBindGroupLayout layout = nullptr;     // null when it binds nothing
        WGPUBindGroup group = nullptr;
        std::vector<assetlib::ShaderBinding> bindings;
        std::vector<assetlib::ShaderSampler> samplers;   // its declared textures
        // Kept to remake the pipeline for another mesh's vertex layout.
        std::string vsWgsl, fsWgsl, vsEntry, fsEntry;
        std::vector<assetlib::ShaderVertexInput> inputs;  // empty: reads no vertex buffer
        uint32_t layoutFlags = 0;                         // the layout the pipeline has
        void release() {
            if (group) wgpuBindGroupRelease(group);
            if (layout) wgpuBindGroupLayoutRelease(layout);
            if (pipeline) wgpuRenderPipelineRelease(pipeline);
            *this = {};
        }
    };
    Program program;
    wgpufwd::ForwardPass forward;                // the scene's passes
    const TextureRegistry* textures = nullptr;   // the runtime's, from init
    // The one mesh it draws, a cooked mesh (useMesh), in the layout its
    // flags describe. None: the program draws three vertices from nothing.
    struct MeshBuffers {
        WGPUBuffer vertices = nullptr, indices = nullptr;
        uint32_t flags = 0, indexCount = 0;
        bool use32 = true;
        void release() {
            if (vertices) wgpuBufferRelease(vertices);
            if (indices) wgpuBufferRelease(indices);
            *this = {};
        }
    };
    MeshBuffers mesh;
    // What a texture binding gets when no texture is named for it, by the
    // fallback's name; and the one sampler every sampler binding gets.
    WGPUTexture white = nullptr, flatNormal = nullptr;
    WGPUTextureView whiteView = nullptr, flatNormalView = nullptr;
    WGPUSampler linear = nullptr;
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

    // A game's UI (wgpu_ui.h): made on the first prepareUi, so a game that
    // shows none makes no UI pipeline and uploads no atlas.
    std::unique_ptr<wgpuui::UiPass> ui;
    bool uiRefused = false;              // its init failed once: said once
    struct UiPanel {
        LibguiUi* ui = nullptr;
        WGPUTextureView view = nullptr;  // the seam's (adopted), freed with the registry's texture
        TextureHandle texture;           // in the texture registry
        MaterialHandle material;         // in the material registry
        uint16_t width = 0, height = 0;
        bool pending = false;            // submitted, not yet drawn
    };
    std::vector<UiPanel> panels;
    struct UiImage { WGPUTexture texture = nullptr; WGPUTextureView view = nullptr; };
    std::unordered_map<uint64_t, UiImage> images;   // libgui's index -> the texture, owned here
    UiPanel* panel(LibguiUi* u) {
        for (UiPanel& p : panels)
            if (p.ui == u) return &p;
        return nullptr;
    }

    WGPUShaderModule module(const char* wgsl, size_t len, const char* label) {
        WGPUShaderSourceWGSL src = WGPU_SHADER_SOURCE_WGSL_INIT;
        src.code = WGPUStringView{wgsl, len};
        WGPUShaderModuleDescriptor smd = WGPU_SHADER_MODULE_DESCRIPTOR_INIT;
        smd.nextInChain = &src.chain;
        smd.label = sv(label);
        return wgpuDeviceCreateShaderModule(device, &smd);
    }

    // A pipeline drawing into this renderer's target from WGSL, one module per
    // stage, reading `inputs` from a vertex buffer laid out as `flags`
    // describes (the cooked format: mesh_asset.h). Null with `why`.
    WGPURenderPipeline makePipeline(std::string_view vsWgsl, const std::string& vsEntry,
                                    std::string_view fsWgsl, const std::string& fsEntry,
                                    const std::string& name, WGPUBindGroupLayout groupLayout,
                                    const std::vector<assetlib::ShaderVertexInput>& inputs,
                                    uint32_t flags, std::string& why) {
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
        // An explicit layout, from the shader's bindings rather than from what
        // wgpu sees each stage use, so one bind group serves both stages.
        WGPUPipelineLayoutDescriptor pld = WGPU_PIPELINE_LAYOUT_DESCRIPTOR_INIT;
        pld.bindGroupLayoutCount = groupLayout ? 1 : 0;
        pld.bindGroupLayouts = groupLayout ? &groupLayout : nullptr;
        WGPUPipelineLayout layout = wgpuDeviceCreatePipelineLayout(device, &pld);
        WGPURenderPipelineDescriptor pd = WGPU_RENDER_PIPELINE_DESCRIPTOR_INIT;
        pd.label = sv(label.c_str());
        pd.layout = layout;
        pd.vertex.module = vs;
        pd.vertex.entryPoint = WGPUStringView{vsEntry.data(), vsEntry.size()};
        std::vector<WGPUVertexAttribute> attrs;
        for (const auto& in : inputs) {
            WGPUVertexAttribute a = WGPU_VERTEX_ATTRIBUTE_INIT;
            a.format = wgpugpu::vertexFormat(in.attribute);
            a.offset = assetlib::vertexAttributeOffset(flags, assetlib::VertexFlags(in.attribute));
            a.shaderLocation = in.location;
            attrs.push_back(a);
        }
        WGPUVertexBufferLayout vbl = WGPU_VERTEX_BUFFER_LAYOUT_INIT;
        vbl.stepMode = WGPUVertexStepMode_Vertex;
        vbl.arrayStride = assetlib::vertexStride(flags);
        vbl.attributeCount = attrs.size();
        vbl.attributes = attrs.data();
        if (!inputs.empty()) {
            pd.vertex.bufferCount = 1;
            pd.vertex.buffers = &vbl;
        }
        pd.fragment = &fs;
        WGPURenderPipeline p = wgpuDeviceCreateRenderPipeline(device, &pd);
        if (layout) wgpuPipelineLayoutRelease(layout);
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

    WGPUTextureView pixel(WGPUTexture& tex, const uint8_t rgba[4], const char* label) {
        WGPUTextureDescriptor td = WGPU_TEXTURE_DESCRIPTOR_INIT;
        td.label = sv(label);
        td.usage = WGPUTextureUsage_TextureBinding | WGPUTextureUsage_CopyDst;
        td.size = {1, 1, 1};
        td.format = WGPUTextureFormat_RGBA8Unorm;
        tex = wgpuDeviceCreateTexture(device, &td);
        if (!tex) return nullptr;
        WGPUTexelCopyTextureInfo dst = WGPU_TEXEL_COPY_TEXTURE_INFO_INIT;
        dst.texture = tex;
        WGPUTexelCopyBufferLayout layout = WGPU_TEXEL_COPY_BUFFER_LAYOUT_INIT;
        layout.bytesPerRow = 4;
        layout.rowsPerImage = 1;
        const WGPUExtent3D one = {1, 1, 1};
        wgpuQueueWriteTexture(queue, &dst, rgba, 4, &layout, &one);
        return wgpuTextureCreateView(tex, nullptr);
    }

    // The fallback a name stands for ("white", "flatNormal"; empty is white).
    WGPUTextureView fallbackView(const std::string& name) const {
        if (name.empty() || name == "white") return whiteView;
        if (name == "flatNormal") return flatNormalView;
        return nullptr;
    }

    // The bind group for `prog`: each texture binding gets the texture the
    // material names for it, else its fallback; each sampler binding the
    // linear sampler. Null with `why` when it cannot be filled.
    WGPUBindGroup makeGroup(const Program& prog, const Material* mat, std::string& why) {
        if (!prog.layout) return nullptr;
        std::vector<WGPUBindGroupEntry> entries;
        for (const auto& b : prog.bindings) {
            WGPUBindGroupEntry e = WGPU_BIND_GROUP_ENTRY_INIT;
            e.binding = b.binding;
            if (b.kind == assetlib::kBindSampler) {
                e.sampler = linear;
            } else {
                std::string fallback;
                WGPUTextureView loaded = nullptr;
                for (const auto& smp : prog.samplers)
                    if (smp.name == b.name) fallback = smp.fallback;
                if (mat) {
                    for (const auto& tb : mat->textureBinds) {
                        if (tb.name != b.name) continue;
                        fallback = tb.fallback;
                        // A loaded texture: the registry's, uploaded through
                        // the seam while this renderer's backend was in.
                        // One that is not wgpu's is refused, not drawn with
                        // the fallback.
                        if (tb.texture.valid()) {
                            const Texture* t = textures ? textures->getTexture(tb.texture) : nullptr;
                            loaded = t ? wgpugpu::textureView(device, t->handle) : nullptr;
                            if (!loaded) {
                                why = "material texture \"" + b.name + "\" is not a texture "
                                      "this renderer uploaded (none in the registry, or another "
                                      "renderer's)";
                                return nullptr;
                            }
                        }
                    }
                }
                e.textureView = loaded ? loaded : fallbackView(fallback);
                if (!e.textureView) {
                    why = "texture \"" + b.name + "\": no fallback called \"" + fallback + "\"";
                    return nullptr;
                }
            }
            entries.push_back(e);
        }
        WGPUBindGroupDescriptor gd = WGPU_BIND_GROUP_DESCRIPTOR_INIT;
        gd.label = sv(prog.name.c_str());
        gd.layout = prog.layout;
        gd.entryCount = entries.size();
        gd.entries = entries.data();
        WGPUBindGroup g = wgpuDeviceCreateBindGroup(device, &gd);
        if (!g) why = "the bind group could not be made";
        return g;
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

bool WgpuRenderer::init(void* nwh, int width, int height, flecs::world& editorWorld,
                        AssetRegistry& assets, TextureRegistry& textures, MaterialRegistry& materials,
                        SkeletonRegistry& skeletons) {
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
    // Every texture compression the adapter has: which one a project's
    // textures are in is its cook target's choice (COOK_TEX_TARGET).
    std::vector<WGPUFeatureName> features;
    for (WGPUFeatureName f : {WGPUFeatureName_TextureCompressionBC, WGPUFeatureName_TextureCompressionETC2,
                              WGPUFeatureName_TextureCompressionASTC})
        if (wgpuAdapterHasFeature(g.adapter, f)) features.push_back(f);
    // GPU time, where the adapter can measure it (the comparison with bgfx).
    const bool timestamps = wgpuAdapterHasFeature(g.adapter, WGPUFeatureName_TimestampQuery);
    if (timestamps) features.push_back(WGPUFeatureName_TimestampQuery);
    dd.requiredFeatureCount = features.size();
    dd.requiredFeatures = features.data();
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
    g.textures = &textures;
    m_textures = &textures;
    m_materials = &materials;
    m_editorWorld = &editorWorld;
    m_extract.attach(editorWorld, assets, &skeletons);
    // The upload seam is this device's from here: the runtime's loaders make
    // wgpu buffers and textures (render/gpu_backend.h).
    if (!wgpugpu::open(g.device, g.queue))
        LOG_WARN("Renderer", "forward-wgpu: another wgpu device has the upload seam; this "
                 "renderer draws none of the engine's meshes or textures");

    if (g.surface) {
        WGPUSurfaceCapabilities caps = WGPU_SURFACE_CAPABILITIES_INIT;
        if (wgpuSurfaceGetCapabilities(g.surface, g.adapter, &caps) != WGPUStatus_Success || !caps.formatCount)
            return fail("the surface reports no formats");
        // BGRA8Unorm where offered, as the offscreen target: the same bytes
        // either way, and the colour stays as the shader wrote it.
        g.format = caps.formats[0];
        for (size_t i = 0; i < caps.formatCount; ++i)
            if (caps.formats[i] == WGPUTextureFormat_BGRA8Unorm) g.format = WGPUTextureFormat_BGRA8Unorm;
        // Colour stage C: RGBA16Float, written linear by the output pass, on
        // the extended-range layer the platform configured (runtime_boot).
        m_hdrActive = false;
        if (m_wantHdr) {
            for (size_t i = 0; i < caps.formatCount; ++i)
                if (caps.formats[i] == WGPUTextureFormat_RGBA16Float) m_hdrActive = true;
            if (m_hdrActive) {
                g.format = WGPUTextureFormat_RGBA16Float;
                LOG_INFO("Renderer", "forward-wgpu: HDR output: RGBA16Float surface (extended linear)");
            } else {
                LOG_WARN("Renderer", "forward-wgpu: HDR output requested, but the surface offers no "
                         "RGBA16Float — staying SDR");
            }
        }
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

    const uint8_t whitePx[4] = {255, 255, 255, 255}, flatPx[4] = {128, 128, 255, 255};
    g.whiteView = g.pixel(g.white, whitePx, "forward-wgpu white");
    g.flatNormalView = g.pixel(g.flatNormal, flatPx, "forward-wgpu flat normal");
    WGPUSamplerDescriptor sd = WGPU_SAMPLER_DESCRIPTOR_INIT;
    sd.magFilter = WGPUFilterMode_Linear;
    sd.minFilter = WGPUFilterMode_Linear;
    sd.addressModeU = sd.addressModeV = WGPUAddressMode_Repeat;
    g.linear = wgpuDeviceCreateSampler(g.device, &sd);
    if (!g.whiteView || !g.flatNormalView || !g.linear) return fail("the fallback textures could not be made");

    std::string why;
    g.forward.setShadowResolution(m_shadowResolution);
    g.forward.setDebugDraw(m_debugDraw);
    if (!g.forward.init(g.device, g.queue, g.format, {g.whiteView, g.flatNormalView, g.linear}, why))
        return fail(why);
    if (timestamps) g.forward.enableTimestamps(wgpuQueueGetTimestampPeriod(g.queue));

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
    // The UI: a panel still live outlived its owner's releaseUi; its texture
    // goes with the seam below, its material with the registry.
    m_uiFrame = nullptr;
    g.panels.clear();
    for (auto& [id, im] : g.images) {
        if (im.view) wgpuTextureViewRelease(im.view);
        if (im.texture) wgpuTextureRelease(im.texture);
    }
    g.images.clear();
#if ENGINE_WITH_GAME_UI
    if (g.ui) g.ui->shutdown();
#endif
    g.ui.reset();
    g.program.release();
    g.mesh.release();
    g.forward.release();
    // The seam closed before the device goes: what the loaders still hold is
    // released here, and their destroys become no-ops.
    wgpugpu::close(g.device);
    if (g.linear) wgpuSamplerRelease(g.linear);
    if (g.whiteView) wgpuTextureViewRelease(g.whiteView);
    if (g.white) wgpuTextureRelease(g.white);
    if (g.flatNormalView) wgpuTextureViewRelease(g.flatNormalView);
    if (g.flatNormal) wgpuTextureRelease(g.flatNormal);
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

void WgpuRenderer::renderToBackbuffer(const float view[16], const float proj[16], const float clear[4],
                                      flecs::world* world) {
    if (clear) std::memcpy(m_clear, clear, sizeof m_clear);
    if (m_programOnly || !m_gpu || !m_gpu->device || !view || !proj) return;
    flecs::world* w = world ? world : m_editorWorld;
    if (!w) return;
    const RenderView rv = m_extract.build(*w, view, proj);
    m_gpu->forward.prepare(rv, *m_materials, *m_gpu->textures);
}

void WgpuRenderer::setDisplayTransform(DisplayView view, const DisplayTransform& t) {
    if (view == DisplayView::Backbuffer) m_display = t;
}

void WgpuRenderer::setDebugDraw(const dbg::DebugDraw* dd) {
    m_debugDraw = dd;
    if (m_gpu) m_gpu->forward.setDebugDraw(dd);
}

void WgpuRenderer::setShadowResolution(uint32_t px) {
    m_shadowResolution = px;
    if (m_gpu) m_gpu->forward.setShadowResolution(px);
}

double WgpuRenderer::gpuTimeMs() const { return m_gpu ? m_gpu->forward.gpuTimeMs() : -1.0; }

uint64_t WgpuRenderer::shadowMapBytes() const { return m_gpu ? m_gpu->forward.shadowMapBytes() : 0; }

const wgpufwd::Stats& WgpuRenderer::forwardStats() const {
    static const wgpufwd::Stats kNone{};
    return m_gpu ? m_gpu->forward.stats() : kNone;
}

void WgpuRenderer::frame() {
    if (!m_gpu || !m_gpu->device) { endFrame(); return; }
    Gpu& g = *m_gpu;
    // A still frame (the runtime drew nothing new: draw-on-change, WO-061)
    // costs nothing and leaves the last picture where it is, as bgfx's back
    // buffer is left. Offscreen, a capture asked for still copies it.
    // The UI this frame: the screen's Ui (where there is a screen) and the
    // panels submitted since they were last drawn.
    LibguiUi* const screenUi = (g.ui && m_uiFrame && g.ui->knows(m_uiFrame) && (g.surface || m_screenUiOnGameView))
                                   ? m_uiFrame : nullptr;
    m_uiFrame = nullptr;   // drawn once; the next frame submits again
    const bool panelsDue = std::any_of(g.panels.begin(), g.panels.end(), [](const Gpu::UiPanel& p) { return p.pending; });
    const bool scene = g.forward.prepared();
    const bool drawing = scene || m_programOnly || screenUi || panelsDue;
    if (!drawing && (g.surface || !g.captureWanted)) {
        // A read-back in flight is waited for here, as a drawn frame waits
        // for its predecessor: its map answers by the next readPixels.
        if (g.mapPending) wgpuDevicePoll(g.device, true, nullptr);
        endFrame();
        return;
    }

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
    m_uiPasses = m_uiDraws = 0;
#if ENGINE_WITH_GAME_UI
    if (g.ui) g.ui->beginFrame();
    // Panels first, each into its texture, so the scene below samples this
    // frame's picture. The background is libgui's clear colour, opaque: a
    // surface in the world, not a window onto what is behind it; given linear,
    // as the sRGB target stores it.
    for (Gpu::UiPanel& p : g.panels) {
        if (!p.pending || !g.ui) continue;
        p.pending = false;
        LibguiColor c{};
        libgui_frame_clear_color(p.ui, &c);
        auto lin = [](float v) { return v <= 0.04045f ? v / 12.92f : std::pow((v + 0.055f) / 1.055f, 2.4f); };
        const float clear[4] = {lin(c.r), lin(c.g), lin(c.b), 1.0f};
        if (g.ui->encode(enc, p.ui, p.view, WGPUTextureFormat_RGBA8UnormSrgb, p.width, p.height, clear,
                         wgpuui::UiPass::Output::Linear)) {
            ++m_uiPasses;
            m_uiDraws += g.ui->lastDraws();
        }
    }
#endif
    if (scene) {
        g.forward.encode(enc, view, w, h, m_clear, m_display);
    } else if (m_programOnly) {
        // The one program alone, on the target cleared to the camera's
        // colour (useTriangle, useShader, useMesh).
        WGPURenderPassColorAttachment ca = WGPU_RENDER_PASS_COLOR_ATTACHMENT_INIT;
        ca.view = view;
        ca.loadOp = WGPULoadOp_Clear;
        ca.storeOp = WGPUStoreOp_Store;
        ca.clearValue = {m_clear[0], m_clear[1], m_clear[2], m_clear[3]};
        WGPURenderPassDescriptor rp = WGPU_RENDER_PASS_DESCRIPTOR_INIT;
        rp.colorAttachmentCount = 1;
        rp.colorAttachments = &ca;
        WGPURenderPassEncoder pass = wgpuCommandEncoderBeginRenderPass(enc, &rp);
        if (g.program.pipeline) {
            wgpuRenderPassEncoderSetPipeline(pass, g.program.pipeline);
            if (g.program.group) wgpuRenderPassEncoderSetBindGroup(pass, 0, g.program.group, 0, nullptr);
            if (g.program.inputs.empty()) {
                wgpuRenderPassEncoderDraw(pass, 3, 1, 0, 0);
            } else if (g.mesh.vertices) {
                // useShader and useMesh made the pipeline for this mesh's layout.
                wgpuRenderPassEncoderSetVertexBuffer(pass, 0, g.mesh.vertices, 0, WGPU_WHOLE_SIZE);
                wgpuRenderPassEncoderSetIndexBuffer(pass, g.mesh.indices,
                    g.mesh.use32 ? WGPUIndexFormat_Uint32 : WGPUIndexFormat_Uint16, 0, WGPU_WHOLE_SIZE);
                wgpuRenderPassEncoderDrawIndexed(pass, g.mesh.indexCount, 1, 0, 0, 0);
            }   // a shader that reads vertices, and no mesh: nothing to draw
        }
        wgpuRenderPassEncoderEnd(pass);
        wgpuRenderPassEncoderRelease(pass);
    }

#if ENGINE_WITH_GAME_UI
    // The screen's UI over everything the frame drew, blended. Alone (a
    // title screen, a game with no camera yet) it clears first, as bgfx's,
    // since a window's texture holds nothing of the last frame. An
    // extended-range surface takes linear colour, as the output pass writes.
    if (screenUi) {
        const float black[4] = {0, 0, 0, 1};
        const bool over = scene || m_programOnly;
        if (g.ui->encode(enc, screenUi, view, g.format, w, h, over ? nullptr : black,
                         g.format == WGPUTextureFormat_RGBA16Float ? wgpuui::UiPass::Output::Linear
                                                                   : wgpuui::UiPass::Output::Screen)) {
            ++m_uiPasses;
            m_uiDraws += g.ui->lastDraws();
        }
    }
#endif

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
    g.forward.afterSubmit();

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
    // An extended-range surface is not 8-bit sRGB: nothing to hand back in
    // the capture's shape.
    if (view != drawn || (g.surface && !g.surfaceCopies) || g.format == WGPUTextureFormat_RGBA16Float)
        return ENG_ERROR_UNSUPPORTED;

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

// ── A game's UI (WO-148) ────────────────────────────────────────────────────

bool WgpuRenderer::makeUi() {
#if ENGINE_WITH_GAME_UI
    if (!m_gpu || !m_gpu->device) return false;
    Gpu& g = *m_gpu;
    if (g.ui) return true;
    if (g.uiRefused) return false;
    auto pass = std::make_unique<wgpuui::UiPass>();
    std::string error;
    if (!pass->init(g.device, g.queue, error)) {
        // A libgui whose contract or vertex the shader was not ported for:
        // drawn nearly right is worse than not drawn.
        LOG_ERROR("Renderer", "forward-wgpu: game UI is not drawn: %s", error.c_str());
        g.uiRefused = true;
        return false;
    }
    g.ui = std::move(pass);
    return true;
#else
    return false;
#endif
}

bool WgpuRenderer::prepareUi(LibguiUi* ui) {
    // No screen to draw over offscreen, unless the offscreen target is the
    // game's screen (setScreenUiOnGameView); a panel needs none.
    if (!ui || !m_gpu || (!m_gpu->surface && !m_screenUiOnGameView) || !makeUi()) return false;
#if ENGINE_WITH_GAME_UI
    m_gpu->ui->prepareUi(ui);
#endif
    return true;
}

uint32_t WgpuRenderer::prepareUiPanel(LibguiUi* ui, uint16_t width, uint16_t height) {
    if (!ui || !width || !height || !m_textures || !m_materials || !m_gpu) return 0;
    Gpu& g = *m_gpu;
    if (Gpu::UiPanel* p = g.panel(ui)) return p->material.id;   // prepared already
    if (g.panels.size() >= kMaxUiPanels) {
        LOG_ERROR("Renderer", "forward-wgpu: a UI panel is refused: %u are live, the most this renderer draws",
                  kMaxUiPanels);
        return 0;
    }
    if (!makeUi()) return 0;
    // sRGB, because the scene samples base colour as sRGB; the UI shader
    // writes linear colour into it.
    WGPUTextureDescriptor td = WGPU_TEXTURE_DESCRIPTOR_INIT;
    td.label = sv("forward-wgpu UI panel");
    td.usage = WGPUTextureUsage_RenderAttachment | WGPUTextureUsage_TextureBinding;
    td.size = {width, height, 1};
    td.format = WGPUTextureFormat_RGBA8UnormSrgb;
    WGPUTexture tex = wgpuDeviceCreateTexture(g.device, &td);
    WGPUTextureView view = tex ? wgpuTextureCreateView(tex, nullptr) : nullptr;
    // The seam owns it from here, so the texture registry frees it as any.
    const gpu::TextureHandle h = view ? wgpugpu::adoptTexture(g.device, tex, view) : gpu::TextureHandle{};
    if (!h.valid()) {
        LOG_ERROR("Renderer", "forward-wgpu: a UI panel is refused: no %ux%u render texture in the upload seam",
                  width, height);
        if (view) wgpuTextureViewRelease(view);
        if (tex) wgpuTextureRelease(tex);
        return 0;
    }
    Gpu::UiPanel p;
    p.ui = ui;
    p.view = view;
    p.width = width;
    p.height = height;
    p.texture = m_textures->addTexture(Texture(h, width, height));
    const float white[4] = {1.0f, 1.0f, 1.0f, 1.0f};
    // Fully rough and not metal: a screen in the world, lit like the surfaces
    // around it, with no highlight across its text.
    p.material = m_materials->addMaterial(Material::standard(white, 1.0f, 0.0f, p.texture), "a UI panel");
    if (!p.material.valid()) {
        LOG_ERROR("Renderer", "forward-wgpu: a UI panel is refused: its material could not be made");
        m_textures->removeTexture(p.texture);
        return 0;
    }
#if ENGINE_WITH_GAME_UI
    g.ui->prepareUi(ui);
#endif
    g.panels.push_back(p);
    return p.material.id;
}

void WgpuRenderer::submitUi(LibguiUi* ui) {
    if (m_gpu)
        if (Gpu::UiPanel* p = m_gpu->panel(ui)) { p->pending = true; return; }   // drawn into its texture at frame()
    m_uiFrame = ui;
}

void WgpuRenderer::releaseUi(LibguiUi* ui) {
    if (m_uiFrame == ui) m_uiFrame = nullptr;
    if (!m_gpu || !ui) return;
    Gpu& g = *m_gpu;
    for (auto it = g.panels.begin(); it != g.panels.end(); ++it) {
        if (it->ui != ui) continue;
        if (m_materials) m_materials->removeMaterial(it->material);
        if (m_textures) m_textures->removeTexture(it->texture);   // the seam releases the GPU texture
        g.panels.erase(it);
        break;
    }
#if ENGINE_WITH_GAME_UI
    if (g.ui) g.ui->releaseUi(ui);
#endif
}

uint64_t WgpuRenderer::createUiImage(uint16_t width, uint16_t height, const void* rgba) {
    if (!width || !height || !rgba || !makeUi()) return 0;
#if ENGINE_WITH_GAME_UI
    Gpu& g = *m_gpu;
    if (g.images.size() >= kMaxUiImages) {
        LOG_ERROR("Renderer", "forward-wgpu: a UI image is refused: %zu are live, the most this renderer holds",
                  kMaxUiImages);
        return 0;
    }
    WGPULimits limits = WGPU_LIMITS_INIT;
    if (wgpuDeviceGetLimits(g.device, &limits) == WGPUStatus_Success &&
        (width > limits.maxTextureDimension2D || height > limits.maxTextureDimension2D)) {
        LOG_ERROR("Renderer", "forward-wgpu: a UI image is refused: %ux%u is past this GPU's %u a side", width,
                  height, limits.maxTextureDimension2D);
        return 0;
    }
    // UNORM, not sRGB: libgui's colours are sRGB-encoded and stay so to the
    // screen (its render contract), as bgfx's RGBA8 image.
    WGPUTextureDescriptor td = WGPU_TEXTURE_DESCRIPTOR_INIT;
    td.label = sv("forward-wgpu UI image");
    td.usage = WGPUTextureUsage_TextureBinding | WGPUTextureUsage_CopyDst;
    td.size = {width, height, 1};
    td.format = WGPUTextureFormat_RGBA8Unorm;
    Gpu::UiImage im;
    im.texture = wgpuDeviceCreateTexture(g.device, &td);
    if (!im.texture) {
        LOG_ERROR("Renderer", "forward-wgpu: a UI image is refused: no %ux%u texture", width, height);
        return 0;
    }
    WGPUTexelCopyTextureInfo to = WGPU_TEXEL_COPY_TEXTURE_INFO_INIT;
    to.texture = im.texture;
    WGPUTexelCopyBufferLayout layout = WGPU_TEXEL_COPY_BUFFER_LAYOUT_INIT;
    layout.bytesPerRow = uint32_t(width) * 4;
    layout.rowsPerImage = height;
    const WGPUExtent3D extent{width, height, 1};
    wgpuQueueWriteTexture(g.queue, &to, rgba, size_t(width) * height * 4, &layout, &extent);
    im.view = wgpuTextureCreateView(im.texture, nullptr);
    const uint64_t id = g.ui->registerTexture(im.view);
    g.images[id] = im;
    return id;
#else
    return 0;
#endif
}

void WgpuRenderer::destroyUiImage(uint64_t image) {
    if (!m_gpu) return;
    Gpu& g = *m_gpu;
    auto it = g.images.find(image);
    if (it == g.images.end()) return;
#if ENGINE_WITH_GAME_UI
    if (g.ui) g.ui->releaseTexture(image);
#endif
    // wgpu keeps it alive for a frame already recorded with it.
    if (it->second.view) wgpuTextureViewRelease(it->second.view);
    if (it->second.texture) wgpuTextureRelease(it->second.texture);
    g.images.erase(it);
}

void WgpuRenderer::useTriangle() {
    if (!m_gpu || !m_gpu->device) return;
    Gpu& g = *m_gpu;
    std::string why;
    Gpu::Program prog;
    prog.name = "triangle";
    prog.pipeline = g.makePipeline(kTriangleWgsl, "vsMain", kTriangleWgsl, "fsMain", "triangle",
                                   nullptr, {}, 0, why);
    if (!prog.pipeline) { LOG_ERROR("Renderer", "forward-wgpu: %s", why.c_str()); return; }
    g.program.release();
    g.program = std::move(prog);
    m_programOnly = true;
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

    // Its bindings, as its cook recorded them from Slang's reflection: a
    // texture the shader declared for materials, or a sampler. Anything else
    // is a resource this renderer does not provide yet, refused by name.
    std::vector<WGPUBindGroupLayoutEntry> entries;
    for (const auto& b : sh.bindings) {
        WGPUBindGroupLayoutEntry e = WGPU_BIND_GROUP_LAYOUT_ENTRY_INIT;
        e.binding = b.binding;
        e.visibility = WGPUShaderStage_Vertex | WGPUShaderStage_Fragment;
        if (b.group != 0)
            return refuse("shader \"" + sh.name + "\": \"" + b.name + "\" is in group "
                          + std::to_string(b.group) + "; forward-wgpu binds group 0 only");
        if (b.kind == assetlib::kBindSampler) {
            e.sampler.type = WGPUSamplerBindingType_Filtering;
        } else if (b.kind == assetlib::kBindTexture2D && sh.findSampler(b.name)) {
            e.texture.sampleType = WGPUTextureSampleType_Float;
            e.texture.viewDimension = WGPUTextureViewDimension_2D;
        } else {
            return refuse("shader \"" + sh.name + "\" binds \"" + b.name + "\", which is not a "
                          "texture it declared for materials: forward-wgpu provides no "
                          "engine resources yet");
        }
        entries.push_back(e);
    }

    Gpu::Program prog;
    prog.name = sh.name;
    prog.bindings = sh.bindings;
    prog.samplers = sh.samplers;
    if (!entries.empty()) {
        WGPUBindGroupLayoutDescriptor ld = WGPU_BIND_GROUP_LAYOUT_DESCRIPTOR_INIT;
        ld.entryCount = entries.size();
        ld.entries = entries.data();
        prog.layout = wgpuDeviceCreateBindGroupLayout(g.device, &ld);
    }
    const char* blob = reinterpret_cast<const char*>(sh.blob.data());
    prog.vsWgsl.assign(blob + v->vsOffset, v->vsSize);
    prog.fsWgsl.assign(blob + v->fsOffset, v->fsSize);
    prog.vsEntry = sh.vsEntry;
    prog.fsEntry = sh.fsEntry;
    prog.inputs = sh.vertexInputs;
    // Laid out for the mesh it will draw; with none yet, for its inputs alone
    // (packed, as a mesh of exactly those attributes would be), so a shader
    // that does not compile is refused now, not at the first mesh.
    uint32_t wants = 0;
    for (const auto& in : prog.inputs) wants |= in.attribute;
    if (g.mesh.vertices && (g.mesh.flags & wants) != wants) {
        for (const auto& in : prog.inputs)
            if (!(g.mesh.flags & in.attribute))
                return refuse("shader \"" + sh.name + "\" reads " + semanticOf(in.attribute)
                              + ", which the mesh it would draw does not carry");
    }
    prog.layoutFlags = g.mesh.vertices ? g.mesh.flags : wants;
    std::string w;
    prog.pipeline = g.makePipeline(prog.vsWgsl, prog.vsEntry, prog.fsWgsl, prog.fsEntry, sh.name,
                                   prog.layout, prog.inputs, prog.layoutFlags, w);
    if (prog.pipeline && prog.layout) prog.group = g.makeGroup(prog, nullptr, w);
    if (!prog.pipeline || (prog.layout && !prog.group)) {
        prog.release();
        return refuse("shader \"" + sh.name + "\": " + w);
    }
    g.program.release();
    g.program = std::move(prog);
    m_programOnly = true;
    return true;
}

bool WgpuRenderer::useMaterial(const Material& material, std::string* why) {
    if (!m_gpu || !m_gpu->device) {
        if (why) *why = "useMaterial before init";
        return false;
    }
    Gpu& g = *m_gpu;
    if (!g.program.layout) return true;   // it binds nothing
    std::string w;
    WGPUBindGroup group = g.makeGroup(g.program, &material, w);
    if (!group) {
        LOG_ERROR("Renderer", "forward-wgpu: shader \"%s\": %s", g.program.name.c_str(), w.c_str());
        if (why) *why = w;
        return false;
    }
    wgpuBindGroupRelease(g.program.group);
    g.program.group = group;
    return true;
}

bool WgpuRenderer::useMesh(gpu::VertexBufferHandle vbh, gpu::IndexBufferHandle ibh,
                           uint32_t indexCount, std::string* why) {
    auto refuse = [&](std::string w) {
        LOG_ERROR("Renderer", "forward-wgpu: %s", w.c_str());
        if (why) *why = std::move(w);
        return false;
    };
    if (!m_gpu || !m_gpu->device) return refuse("useMesh before init");
    Gpu& g = *m_gpu;
    // The handles are the seam's (gpu.h): what the runtime's loaders made
    // while this renderer's backend was installed. Another's, or a destroyed
    // one, is not a buffer here.
    const wgpugpu::VertexBuffer vb = wgpugpu::vertexBuffer(g.device, vbh);
    const wgpugpu::IndexBuffer ib = wgpugpu::indexBuffer(g.device, ibh);
    if (!vb.buffer || !ib.buffer)
        return refuse("a mesh whose buffers are not wgpu's (made by another renderer, or destroyed)");
    if (indexCount == 0 || uint64_t(indexCount) * (ib.use32 ? 4 : 2) > ib.bytes)
        return refuse("a draw of " + std::to_string(indexCount) + " indices from a buffer of "
                      + std::to_string(ib.bytes) + " bytes");
    for (const auto& in : g.program.inputs)
        if (!(vb.flags & in.attribute))
            return refuse("shader \"" + g.program.name + "\" reads "
                          + semanticOf(in.attribute) + ", which this mesh does not carry");

    // The pipeline reads vertices as this mesh lays them out.
    if (!g.program.inputs.empty() && g.program.layoutFlags != vb.flags) {
        std::string w;
        WGPURenderPipeline p = g.makePipeline(g.program.vsWgsl, g.program.vsEntry, g.program.fsWgsl,
                                              g.program.fsEntry, g.program.name, g.program.layout,
                                              g.program.inputs, vb.flags, w);
        if (!p) return refuse("shader \"" + g.program.name + "\": " + w);
        wgpuRenderPipelineRelease(g.program.pipeline);
        g.program.pipeline = p;
        g.program.layoutFlags = vb.flags;
    }
    // Held, not owned: the seam's pool owns them, and destroying the mesh
    // there leaves these references until the next useMesh or shutdown.
    wgpuBufferAddRef(vb.buffer);
    wgpuBufferAddRef(ib.buffer);
    g.mesh.release();
    g.mesh.vertices = vb.buffer;
    g.mesh.indices = ib.buffer;
    g.mesh.flags = vb.flags;
    g.mesh.indexCount = indexCount;
    g.mesh.use32 = ib.use32;
    m_programOnly = true;
    return true;
}
