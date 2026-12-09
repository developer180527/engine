// librhi_renderer.cpp — the librhi renderer's device, frame and read-back.
// See librhi_renderer.h for what it draws today and what it does not yet.
//
// librhi's C API (rhi.h, rhi_present.h), as the wgpu renderer uses wgpu-native's:
// its C++ wrapper (rhi.hpp) needs C++23 (std::expected) and the engine is C++20.
#include "render/librhi/librhi_renderer.h"

#include <atomic>
#include <cstring>
#include <string>
#include <vector>

#include <rhi/rhi.h>
#include <rhi/rhi_present.h>

#include <assetlib/mesh_asset.h>
#include <assetlib/shader_asset.h>
#include <assetlib/texture_asset.h>

#include "core/logger.h"
#include "render/librhi/librhi_forward.h"
#include "render/librhi/librhi_gpu.h"
#include "render/material.h"
#include "render/metal_layer.h"
#include "render/texture.h"
#include "render/texture_registry.h"

namespace {

// shaders/triangle.slang compiled to a metallib as the engine builds
// (engine_slang_metallib_header): `kTriangleMetallib`, `kTriangleMetallib_size`.
#include "librhi/triangle_metallib.h"

// The format of what is drawn, window or not: the same bytes either way, and
// the colour stays as the shader wrote it (as wgpu's renderer).
constexpr RhiFormat kFormat = RHI_FORMAT_BGRA8_UNORM;

// Copied rows start 256 bytes apart: every backend accepts that pitch.
uint32_t rowPitch(uint32_t width) { return (width * 4u + 255u) & ~255u; }

// A librhi struct zeroed, its struct_size set (rhi.h's RHI_INIT, which is C99).
template <class T> T desc() {
    T d{};
    d.struct_size = uint32_t(sizeof(T));
    return d;
}

bool valid(RhiTexture t) { return t.generation != 0; }
bool valid(RhiBuffer b) { return b.generation != 0; }
bool valid(RhiPipeline p) { return p.generation != 0; }
bool valid(RhiSampler p) { return p.generation != 0; }

// The one pipeline shape this slice draws: three vertices, no bindings, the
// frame's format, no culling. Zero when librhi refuses it.
RhiPipeline makeProgram(RhiDevice* device, RhiShaderBytes vs, RhiShaderBytes fs, const char* name) {
    RhiGraphicsPipelineDesc pd = desc<RhiGraphicsPipelineDesc>();
    pd.vertex = vs;
    pd.fragment = fs;
    pd.color_formats[0] = kFormat;
    pd.color_count = 1;
    pd.cull = RHI_CULL_NONE;
    pd.debug_name = name;
    RhiPipeline p{};
    if (rhiCreateGraphicsPipeline(device, &pd, &p) != RHI_SUCCESS) return RhiPipeline{};
    return p;
}

// A cooked attribute's semantic ("NORMAL"), for what is refused.
const char* semanticOf(uint32_t attribute) {
    for (const auto& a : assetlib::kVertexAttributes)
        if (a.flag == attribute) return a.semantic;
    return "an unknown attribute";
}

const char* backendLabel(RhiBackend b) {
    switch (b) {
        case RHI_BACKEND_METAL: return "Metal 4";
        case RHI_BACKEND_VULKAN: return "Vulkan 1.3";
        case RHI_BACKEND_D3D12: return "D3D12";
        case RHI_BACKEND_NULL: return "Null";
        default: return "?";
    }
}

}  // namespace

struct LibrhiRenderer::Gpu {
    RhiDevice* device = nullptr;
    RhiSwapchain* swapchain = nullptr;    // a window's; null when drawing offscreen
    RhiPipeline triangle{};
    RhiTexture offscreen{};               // the target when there is no window
    bool seam = false;                    // the upload seam is open on this device

    // The material's textures, as the shader reaches them (librhi.material,
    // shaders/librhi/material.slang): user words 0..7 the bindless index of
    // each texture the shader declared, in its order, word 8 the sampler's.
    // Root constants, set with the pipeline every frame.
    std::vector<assetlib::ShaderSampler> samplers;   // the current shader's
    std::vector<assetlib::ShaderVertexInput> inputs; // likewise: what a mesh must carry
    // Words 0..8 the material's (above); 9 the mesh's vertex buffer's
    // bindless index, 10 its vertex flags (shaders/librhi/mesh.slang).
    uint32_t materialWords[11] = {};

    // The mesh drawn (useMesh), as the seam's handles: looked up every
    // frame, so one destroyed since is not drawn rather than drawn from a
    // dead buffer. No vertex buffer: three vertices, as the triangle.
    gpu::VertexBufferHandle meshVb{};
    gpu::IndexBufferHandle meshIb{};
    uint32_t meshIndices = 0;
    bool meshGoneSaid = false;
    RhiTexture white{}, flatNormal{};     // fallbacks: the renderer's own
    RhiSampler linear{};
    TextureRegistry* textures = nullptr;

    librhifwd::ForwardPass forward;       // the scene's passes

    RhiTexture fallback(const std::string& name) const {
        if (name.empty() || name == "white") return white;
        if (name == "flatNormal") return flatNormal;
        return RhiTexture{};
    }

    // Offscreen, nothing paces the frames as a swapchain's acquire does: the
    // last two submissions, the older waited for before a third is recorded.
    RhiTimelineValue inFlight[2] = {0, 0};
    uint32_t frameIndex = 0;

    // Read-back (the `capture` shape): asked for by readPixels, copied by the
    // next frame(), read once the GPU has passed `copyDone`.
    RhiBuffer readback{};
    uint64_t readbackBytes = 0;
    bool captureWanted = false;
    bool copyPending = false;
    RhiTimelineValue copyDone = 0;
    uint32_t captureW = 0, captureH = 0;

    // librhi's validation errors and a lost device, counted (and logged), so a
    // test fails on one instead of reading a log. librhi's default prints and
    // aborts; a renderer says what went wrong and carries on.
    std::atomic<uint32_t> errors{0};

    void error(const char* what) {
        errors.fetch_add(1);
        LOG_ERROR("Renderer", "forward-librhi: %s: %s", what, rhiGetLastErrorMessage());
    }
};

LibrhiRenderer::LibrhiRenderer() = default;
LibrhiRenderer::~LibrhiRenderer() { shutdown(); }

uint32_t LibrhiRenderer::gpuErrors() const { return m_gpu ? m_gpu->errors.load() : m_errorsAtShutdown; }

const char* LibrhiRenderer::backendName() const {
    return m_gpu && m_gpu->device ? backendLabel(rhiGetBackend(m_gpu->device)) : "none";
}

bool LibrhiRenderer::init(void* nwh, int width, int height, flecs::world& world, AssetRegistry& assets,
                          TextureRegistry& textures, MaterialRegistry& materials, SkeletonRegistry& skeletons) {
    auto fail = [&](std::string why) {
        m_initError = "forward-librhi: " + why;
        LOG_ERROR("Renderer", "%s", m_initError.c_str());
        shutdown();
        return false;
    };
    m_gpu = std::make_unique<Gpu>();
    Gpu& g = *m_gpu;

    if ((rhiGetAbiVersion() >> 16) != RHI_ABI_VERSION_MAJOR)
        return fail("librhi's ABI major version differs from rhi.h");
    RhiDeviceDesc dd = desc<RhiDeviceDesc>();
    dd.abi_version = RHI_ABI_VERSION;
    dd.backend = RHI_BACKEND_AUTO;   // never the Null backend, which draws nothing
    dd.validation_user = &g.errors;
    dd.on_validation = [](const char* msg, size_t len, void* u) {
        static_cast<std::atomic<uint32_t>*>(u)->fetch_add(1);
        LOG_ERROR("Renderer", "forward-librhi: librhi validation: %.*s", int(len), msg);
    };
    if (nwh) rhiPresentPrepareDeviceDesc(&dd);   // Vulkan's window-system extensions
    if (rhiCreateDevice(&dd, &g.device) != RHI_SUCCESS || !g.device)
        return fail(std::string("no librhi device: ") + rhiGetLastErrorMessage());

    if (nwh) {
        const metallayer::Surface s = metallayer::attach(nwh);
        if (!s.layer) return fail("the window has no surface librhi can present into");
        m_width = s.width ? s.width : uint32_t(width > 0 ? width : 1);
        m_height = s.height ? s.height : uint32_t(height > 0 ? height : 1);
        RhiSwapchainDesc sd = desc<RhiSwapchainDesc>();
        sd.native_surface = s.layer;
        sd.width = m_width;
        sd.height = m_height;
        sd.format = kFormat;
        sd.present_mode = m_vsync ? RHI_PRESENT_VSYNC : RHI_PRESENT_IMMEDIATE;
        if (rhiCreateSwapchain(g.device, &sd, &g.swapchain) != RHI_SUCCESS || !g.swapchain)
            return fail(std::string("the swapchain could not be made: ") + rhiGetLastErrorMessage());
    } else {
        m_width = uint32_t(width > 0 ? width : 1);
        m_height = uint32_t(height > 0 ? height : 1);
        RhiTextureDesc td = desc<RhiTextureDesc>();
        td.dimension = RHI_TEXTURE_2D;
        td.format = kFormat;
        td.width = m_width;
        td.height = m_height;
        td.usage = RHI_TEXTURE_USAGE_RENDER_TARGET;
        td.debug_name = "forward-librhi offscreen";
        if (rhiCreateTexture(g.device, &td, &g.offscreen) != RHI_SUCCESS)
            return fail(std::string("the offscreen target could not be made: ") + rhiGetLastErrorMessage());
    }

    g.triangle = makeProgram(g.device, {kTriangleMetallib, size_t(kTriangleMetallib_size), "vsMain", {0, 0}},
                             {kTriangleMetallib, size_t(kTriangleMetallib_size), "fsMain", {0, 0}},
                             "forward-librhi triangle");
    if (!valid(g.triangle))
        return fail(std::string("the triangle pipeline could not be made: ") + rhiGetLastErrorMessage());

    // The fallbacks a texture the material does not name draws with, and the
    // one sampler (linear, repeat) every texture is read through for now.
    const unsigned char whitePx[4] = {255, 255, 255, 255}, flatPx[4] = {128, 128, 255, 255};
    g.white = librhigpu::uploadTexture(g.device, 1, 1, 1, assetlib::kTexRGBA8, gpu::ColourSpace::Linear,
                                       whitePx, 4, "forward-librhi white");
    g.flatNormal = librhigpu::uploadTexture(g.device, 1, 1, 1, assetlib::kTexRGBA8, gpu::ColourSpace::Linear,
                                            flatPx, 4, "forward-librhi flat normal");
    RhiSamplerDesc smp = desc<RhiSamplerDesc>();
    smp.min_mag = RHI_FILTER_LINEAR;
    smp.mip = RHI_FILTER_LINEAR;
    smp.address = RHI_ADDRESS_REPEAT;
    if (!valid(g.white) || !valid(g.flatNormal) || rhiCreateSampler(g.device, &smp, &g.linear) != RHI_SUCCESS)
        return fail(std::string("the fallback textures or the sampler could not be made: ")
                    + rhiGetLastErrorMessage());
    g.materialWords[8] = g.linear.index;
    g.textures = &textures;
    std::string why;
    if (!g.forward.init(g.device, kFormat, {g.white, g.flatNormal, g.linear}, why)) return fail(why);
    g.forward.setShadowResolution(m_shadowResolution);
    g.forward.setDebugDraw(m_debugDraw);
    m_extract.attach(world, assets, &skeletons);
    m_editorWorld = &world;
    m_materials = &materials;
    // The asset path's uploads land on this device while it is up: unless
    // another renderer (a test's first) holds the seam, which stays its.
    g.seam = librhigpu::open(g.device);

    LOG_INFO("Renderer", "forward-librhi: librhi ABI %u.%u, %s, %ux%u, %s%s", rhiGetAbiVersion() >> 16,
             rhiGetAbiVersion() & 0xffff, backendName(), m_width, m_height,
             g.swapchain ? "presenting to the window" : "offscreen",
             g.seam ? "" : ", the upload seam held by another renderer");
    return true;
}

bool LibrhiRenderer::useShader(const assetlib::ShaderAsset& sh, std::string* why) {
    auto refuse = [&](std::string w) {
        if (why) *why = "forward-librhi: \"" + sh.name + "\" " + w;
        return false;
    };
    if (!m_gpu || !m_gpu->device) return refuse("arrived before init, or after shutdown");
    Gpu& g = *m_gpu;
    if (sh.renderer != "librhi")
        return refuse("was cooked for " + (sh.renderer.empty() ? std::string("no renderer") : sh.renderer)
                      + ", not librhi");
    // The profile this backend draws: a metallib on Metal (its SPIR-V and
    // DXIL come with the Vulkan and D3D12 ports).
    if (rhiGetBackend(g.device) != RHI_BACKEND_METAL)
        return refuse(std::string("needs a profile for ") + backendName() + ", which librhi's cook has not yet");
    const assetlib::ShaderVariant* v = sh.find(0, assetlib::kProfileMetallib);
    if (!v) return refuse("has no metallib variant (cooked off a Mac?)");
    if (uint64_t(v->vsOffset) + v->vsSize > sh.blob.size() || uint64_t(v->fsOffset) + v->fsSize > sh.blob.size()
        || !v->vsSize || !v->fsSize || sh.vsEntry.empty() || sh.fsEntry.empty())
        return refuse("is malformed: a stage is missing or outside its blob");
    if (g.meshVb.valid()) {
        const librhigpu::VertexBuffer vb = librhigpu::vertexBuffer(g.device, g.meshVb);
        for (const auto& in : sh.vertexInputs)
            if (!(vb.flags & in.attribute))
                return refuse(std::string("reads ") + semanticOf(in.attribute) + ", which the mesh drawn does not carry");
    }
    const RhiPipeline p = makeProgram(g.device, {sh.blob.data() + v->vsOffset, v->vsSize, sh.vsEntry.c_str(), {0, 0}},
                                      {sh.blob.data() + v->fsOffset, v->fsSize, sh.fsEntry.c_str(), {0, 0}},
                                      "forward-librhi cooked shader");
    if (!valid(p)) {
        g.error("a cooked shader's pipeline was refused");
        return refuse(std::string("was refused by librhi: ") + rhiGetLastErrorMessage());
    }
    // The old pipeline may be in a frame still on the GPU.
    rhiWaitIdle(g.device);
    rhiDestroyPipeline(g.device, g.triangle);
    g.triangle = p;
    m_programOnly = true;
    // Its textures, each its fallback until a material names it.
    g.samplers = sh.samplers;
    g.inputs = sh.vertexInputs;
    for (uint32_t i = 0; i < 8; ++i) g.materialWords[i] = g.white.index;
    for (const auto& smp : g.samplers)
        if (smp.stage < 8) {
            const RhiTexture f = g.fallback(smp.fallback);
            g.materialWords[smp.stage] = (valid(f) ? f : g.white).index;
        }
    return true;
}

void LibrhiRenderer::useTriangle() {
    if (!m_gpu || !m_gpu->device) return;
    Gpu& g = *m_gpu;
    const RhiPipeline p = makeProgram(g.device, {kTriangleMetallib, size_t(kTriangleMetallib_size), "vsMain", {0, 0}},
                                      {kTriangleMetallib, size_t(kTriangleMetallib_size), "fsMain", {0, 0}},
                                      "forward-librhi triangle");
    if (!valid(p)) { g.error("the triangle pipeline could not be made"); return; }
    rhiDestroyPipeline(g.device, g.triangle);
    g.triangle = p;
    m_programOnly = true;
    g.samplers.clear();
    g.inputs.clear();
    g.meshVb = {};
    g.meshIb = {};
    g.meshIndices = 0;
}

bool LibrhiRenderer::useMesh(gpu::VertexBufferHandle vbh, gpu::IndexBufferHandle ibh, uint32_t indexCount,
                             std::string* why) {
    auto refuse = [&](std::string w) {
        LOG_ERROR("Renderer", "forward-librhi: %s", w.c_str());
        if (why) *why = std::move(w);
        return false;
    };
    if (!m_gpu || !m_gpu->device) return refuse("useMesh before init");
    Gpu& g = *m_gpu;
    // The seam's handles: what the runtime's loaders made while this
    // renderer held the seam. Another's, or a destroyed one, is not librhi's.
    const librhigpu::VertexBuffer vb = librhigpu::vertexBuffer(g.device, vbh);
    const librhigpu::IndexBuffer ib = librhigpu::indexBuffer(g.device, ibh);
    if (!valid(vb.buffer) || !valid(ib.buffer))
        return refuse("a mesh whose buffers are not librhi's (made by another renderer, or destroyed)");
    if (indexCount == 0 || uint64_t(indexCount) * (ib.use32 ? 4 : 2) > ib.bytes)
        return refuse("a draw of " + std::to_string(indexCount) + " indices from a buffer of "
                      + std::to_string(ib.bytes) + " bytes");
    for (const auto& in : g.inputs)
        if (!(vb.flags & in.attribute))
            return refuse(std::string("the shader reads ") + semanticOf(in.attribute)
                          + ", which this mesh does not carry");
    g.meshVb = vbh;
    g.meshIb = ibh;
    g.meshIndices = indexCount;
    g.meshGoneSaid = false;
    m_programOnly = true;
    return true;
}

bool LibrhiRenderer::useMaterial(const Material& material, std::string* why) {
    auto refuse = [&](std::string w) {
        LOG_ERROR("Renderer", "forward-librhi: %s", w.c_str());
        if (why) *why = std::move(w);
        return false;
    };
    if (!m_gpu || !m_gpu->device) return refuse("useMaterial before init");
    Gpu& g = *m_gpu;
    // Each texture the shader declared gets the material's texture of the
    // same name (a loaded one: the registry's, uploaded through the seam
    // while this renderer held it), else the fallback. One that is not
    // librhi's is refused, not drawn with the fallback.
    uint32_t words[8];
    std::memcpy(words, g.materialWords, sizeof words);
    for (const auto& smp : g.samplers) {
        if (smp.stage >= 8) return refuse("texture \"" + smp.name + "\" has no slot");
        std::string fb = smp.fallback;
        RhiTexture loaded{};
        for (const auto& tb : material.textureBinds) {
            if (tb.name != smp.name) continue;
            fb = tb.fallback;
            if (tb.texture.valid()) {
                const Texture* t = g.textures ? g.textures->getTexture(tb.texture) : nullptr;
                loaded = t ? librhigpu::texture(g.device, t->handle) : RhiTexture{};
                if (!valid(loaded))
                    return refuse("material texture \"" + smp.name + "\" is not a texture this renderer "
                                  "uploaded (none in the registry, or another renderer's)");
            }
        }
        const RhiTexture use = valid(loaded) ? loaded : g.fallback(fb);
        if (!valid(use)) return refuse("texture \"" + smp.name + "\": no fallback called \"" + fb + "\"");
        words[smp.stage] = use.index;   // its bindless index
    }
    std::memcpy(g.materialWords, words, sizeof words);
    return true;
}

void LibrhiRenderer::shutdown() {
    if (!m_gpu) return;
    Gpu& g = *m_gpu;
    if (g.device) {
        rhiWaitIdle(g.device);   // the GPU done with everything
        g.forward.release();
        if (valid(g.readback)) rhiDestroyBuffer(g.device, g.readback);
        if (valid(g.triangle)) rhiDestroyPipeline(g.device, g.triangle);
        if (valid(g.offscreen)) rhiDestroyTexture(g.device, g.offscreen);
        if (valid(g.white)) rhiDestroyTexture(g.device, g.white);
        if (valid(g.flatNormal)) rhiDestroyTexture(g.device, g.flatNormal);
        if (valid(g.linear)) rhiDestroySampler(g.device, g.linear);
        // The asset path's uploads die with the device: the seam closes first.
        if (g.seam) librhigpu::close(g.device);
        if (g.swapchain) rhiDestroySwapchain(g.swapchain);   // before the device
        rhiDestroyDevice(g.device);
    }
    m_errorsAtShutdown = g.errors.load();   // shutdown's own errors included
    m_gpu.reset();
}

void LibrhiRenderer::resize(int w, int h) {
    if (!m_gpu || !m_gpu->device || w <= 0 || h <= 0) return;
    if (uint32_t(w) == m_width && uint32_t(h) == m_height) return;
    // An offscreen target keeps the size init gave it: nothing resizes a
    // window that is not there.
    if (!m_gpu->swapchain) return;
    m_width = uint32_t(w);
    m_height = uint32_t(h);
    rhiSwapchainResize(m_gpu->swapchain, m_width, m_height);   // the next acquire rebuilds
}

void LibrhiRenderer::renderToBackbuffer(const float view[16], const float proj[16], const float clear[4],
                                        flecs::world* world) {
    if (clear) std::memcpy(m_clear, clear, sizeof m_clear);
    if (m_programOnly || !m_gpu || !m_gpu->device || !view || !proj) return;
    flecs::world* w = world ? world : m_editorWorld;
    if (!w || !m_materials || !m_gpu->textures) return;
    const RenderView rv = m_extract.build(*w, view, proj);
    m_gpu->forward.prepare(rv, *m_materials, *m_gpu->textures);
}

void LibrhiRenderer::setDisplayTransform(DisplayView view, const DisplayTransform& t) {
    if (view == DisplayView::Backbuffer) m_display = t;
}

void LibrhiRenderer::setDebugDraw(const dbg::DebugDraw* dd) {
    m_debugDraw = dd;
    if (m_gpu) m_gpu->forward.setDebugDraw(dd);
}

void LibrhiRenderer::setShadowResolution(uint32_t px) {
    m_shadowResolution = px;
    if (m_gpu) m_gpu->forward.setShadowResolution(px);
}

const librhifwd::Stats& LibrhiRenderer::forwardStats() const {
    static const librhifwd::Stats kNone{};
    return m_gpu ? m_gpu->forward.stats() : kNone;
}

double LibrhiRenderer::gpuTimeMs() const { return m_gpu ? m_gpu->forward.gpuTimeMs() : -1.0; }

uint64_t LibrhiRenderer::shadowMapBytes() const { return m_gpu ? m_gpu->forward.shadowMapBytes() : 0; }

// The frame without a scene: cleared to the camera's colour, and the
// program drawn when one is set (useTriangle, useShader, useMesh).
void LibrhiRenderer::recordProgram(RhiCommandList* cl, RhiTexture target, uint32_t w, uint32_t h) {
    Gpu& g = *m_gpu;
    RhiTransition toTarget{};
    toTarget.texture = target;
    toTarget.layout = RHI_LAYOUT_COLOR_TARGET;
    toTarget.discard = 1;
    rhiCmdTransition(cl, &toTarget, 1);
    RhiRenderingDesc rd = desc<RhiRenderingDesc>();
    rd.color_count = 1;
    rd.colors[0].texture = target;
    rd.colors[0].load = RHI_LOAD_CLEAR;
    rd.colors[0].store = RHI_STORE_STORE;
    std::memcpy(rd.colors[0].clear_color, m_clear, sizeof m_clear);
    rd.width = w;
    rd.height = h;
    rhiCmdBeginRendering(cl, &rd);
    if (!m_programOnly) return rhiCmdEndRendering(cl);   // no view this frame: the clear alone
    rhiCmdSetPipeline(cl, g.triangle);
    // Word 0 is librhi's (the draw ID); the user words from 1.
    bool drawn = false;
    if (g.meshVb.valid()) {
        const librhigpu::VertexBuffer vb = librhigpu::vertexBuffer(g.device, g.meshVb);
        const librhigpu::IndexBuffer ib = librhigpu::indexBuffer(g.device, g.meshIb);
        if (valid(vb.buffer) && valid(ib.buffer)) {
            g.materialWords[9] = vb.buffer.index;
            g.materialWords[10] = vb.flags;
            rhiCmdSetRootConstants(cl, 1, g.materialWords, 11);
            rhiCmdSetIndexBuffer(cl, ib.buffer, 0, ib.use32 ? RHI_INDEX_UINT32 : RHI_INDEX_UINT16);
            rhiCmdDrawIndexed(cl, g.meshIndices, 1, 0, 0, 0, 0);
        } else if (!g.meshGoneSaid) {
            g.meshGoneSaid = true;
            LOG_WARN("Renderer", "forward-librhi: the mesh drawn was destroyed; nothing is drawn until the next");
        }
        drawn = true;
    }
    if (!drawn) {
        rhiCmdSetRootConstants(cl, 1, g.materialWords, 11);
        rhiCmdDraw(cl, 3, 1, 0, 0, 0);
    }
    rhiCmdEndRendering(cl);
}

void LibrhiRenderer::frame() {
    if (!m_gpu || !m_gpu->device) { endFrame(); return; }
    Gpu& g = *m_gpu;

    RhiTexture target{};
    uint32_t w = m_width, h = m_height;
    if (g.swapchain) {
        const RhiResult r = rhiSwapchainAcquire(g.swapchain, &target);
        if (r != RHI_SUCCESS) {
            // No image now draws nothing this frame; a lost device or surface
            // is said, and counted.
            if (r != RHI_ERROR_NOT_READY) g.error("acquire failed");
            endFrame();
            return;
        }
        rhiSwapchainGetSize(g.swapchain, &w, &h);
    } else {
        const uint32_t slot = g.frameIndex % 2;
        if (g.inFlight[slot]) rhiWait(g.device, RHI_QUEUE_GRAPHICS, g.inFlight[slot]);
        target = g.offscreen;
    }

    RhiCommandList* cl = rhiBeginCommandList(g.device, RHI_QUEUE_GRAPHICS);
    if (!cl) { g.error("no command list"); endFrame(); return; }
    // The scene, through the forward passes, when a view was prepared;
    // otherwise the program (tests), or the clear colour alone.
    const bool scene = !m_programOnly && g.forward.prepared();
    if (scene) g.forward.encode(cl, target, w, h, m_clear, m_display);
    else recordProgram(cl, target, w, h);

    // A capture asked for, and the read-back buffer free: the copy goes in
    // this frame.
    bool copying = false;
    if (g.captureWanted && !g.copyPending && w && h) {
        const uint64_t need = uint64_t(rowPitch(w)) * h;
        if (valid(g.readback) && g.readbackBytes < need) {
            rhiDestroyBuffer(g.device, g.readback);
            g.readback = {};
        }
        if (!valid(g.readback)) {
            RhiBufferDesc bd = desc<RhiBufferDesc>();
            bd.usage = RHI_BUFFER_USAGE_COPY_DST;
            bd.size = need;
            bd.memory = RHI_MEMORY_READBACK;
            bd.debug_name = "forward-librhi read-back";
            if (rhiCreateBuffer(g.device, &bd, &g.readback) != RHI_SUCCESS) g.readback = {};
            g.readbackBytes = valid(g.readback) ? need : 0;
        }
        if (valid(g.readback)) {
            RhiTransition toCopy{};
            toCopy.texture = target;
            toCopy.layout = RHI_LAYOUT_COPY_SRC;
            rhiCmdTransition(cl, &toCopy, 1);
            rhiCmdCopyTextureToBuffer(cl, g.readback, 0, rowPitch(w), target, nullptr);
            copying = true;
        }
    }
    if (g.swapchain) {
        RhiTransition toPresent{};
        toPresent.texture = target;
        toPresent.layout = RHI_LAYOUT_PRESENT;
        rhiCmdTransition(cl, &toPresent, 1);
    }
    RhiSubmitDesc sub = desc<RhiSubmitDesc>();
    sub.queue = RHI_QUEUE_GRAPHICS;
    sub.lists = &cl;
    sub.list_count = 1;
    const RhiTimelineValue done = rhiQueueSubmit(g.device, &sub);
    if (!done) g.error("submit failed");
    if (scene) g.forward.submitted(done);

    if (copying && done) {
        g.captureWanted = false;
        g.copyPending = true;
        g.copyDone = done;
        g.captureW = w;
        g.captureH = h;
    }
    if (g.swapchain) {
        if (rhiSwapchainPresent(g.swapchain) != RHI_SUCCESS) g.error("present failed");
    } else {
        g.inFlight[g.frameIndex++ % 2] = done;
    }
    endFrame();
}

EngResult LibrhiRenderer::readPixels(DisplayView view, void* rgba8, uint64_t* size) {
    if (!size) return ENG_ERROR_INVALID_ARGUMENT;
    if (!m_gpu || !m_gpu->device) return ENG_ERROR_UNSUPPORTED;
    Gpu& g = *m_gpu;
    const DisplayView drawn = g.swapchain ? DisplayView::Backbuffer : DisplayView::Scene;
    if (view != drawn) return ENG_ERROR_UNSUPPORTED;

    const uint64_t need = uint64_t(m_width) * m_height * 4;
    if (!rgba8 || *size < need) { *size = need; return ENG_ERROR_BUFFER_TOO_SMALL; }
    *size = need;

    if (g.copyPending) {
        if (rhiGetCompletedValue(g.device, RHI_QUEUE_GRAPHICS) < g.copyDone) return ENG_NOT_READY;
        g.copyPending = false;
        // librhi's rule for reading GPU writes: a wait covering the submission
        // (done already, so it returns at once), then an invalidate (a no-op
        // where memory is coherent, called anyway).
        rhiWait(g.device, RHI_QUEUE_GRAPHICS, g.copyDone);
        rhiInvalidateBuffer(g.device, g.readback, 0, UINT64_MAX);
        // A frame of another size (the window resized since) answers nothing.
        const auto* src = static_cast<const unsigned char*>(rhiMapBuffer(g.device, g.readback));
        if (src && g.captureW == m_width && g.captureH == m_height) {
            auto* dst = static_cast<unsigned char*>(rgba8);
            const uint32_t pitch = rowPitch(m_width);
            for (uint32_t y = 0; y < m_height; ++y) {   // BGRA to RGBA
                const unsigned char* s = src + uint64_t(y) * pitch;
                unsigned char* d = dst + uint64_t(y) * m_width * 4;
                for (uint32_t x = 0; x < m_width; ++x) {
                    d[4 * x + 0] = s[4 * x + 2];
                    d[4 * x + 1] = s[4 * x + 1];
                    d[4 * x + 2] = s[4 * x + 0];
                    d[4 * x + 3] = s[4 * x + 3];
                }
            }
            return ENG_OK;
        }
    }
    // Not yet: the next frame() copies what it draws.
    g.captureWanted = true;
    return ENG_NOT_READY;
}
