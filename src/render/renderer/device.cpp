// ── Renderer: the bgfx device ────────────────────────────────────────────────
//
// ONE concern: bringing the GPU device up and down. init(), shutdown(), and the
// two calls that only exist because the runtime must never touch bgfx itself
// (frame(), homogeneousDepth()). Nothing here knows what a RenderItem is.
//
// This is also where the engine's bgfx allocator lives, so every bgfx/bx byte is
// tagged to the Rendering heap. It is a file-static because it must outlive
// bgfx::shutdown().
#include "render/renderer.h"
#include "render/device_heap.h"
#include "render/renderer/output_pass.h"
#include "render/gpu.h"
#include "render/gpu_bgfx.h"   // fromBgfx — renderer-internal

#include <atomic>
#include <cstdio>
#include <cstdlib>   // getenv: ENGINE_RENDER_TABLE
#include <cstring>
#include <set>
#include <string>

#include <bgfx/bgfx.h>
#include <bx/allocator.h>

#include "core/logger.h"
#include "core/memory/mem.h"
#include <bx/allocators.h>   // bx::PointerAllocator::kDefaultNaturalAlignment
#include "render/forward_pipeline.h"
#include "render/shader/shader_library.h"

// bgfx/bx allocations → Rendering heap. bx funnels everything through one
// realloc-style virtual; the instance must outlive bgfx::shutdown → static.
//
// An alignment of 0 (or anything up to it) means the C runtime's natural
// alignment, which bx takes to be 16 bytes on 64-bit
// (bx::PointerAllocator::kDefaultNaturalAlignment, what bgfx wraps this in
// since bgfx.cmake v1.172). It is NOT alignof(max_align_t): that is 8 on Apple
// arm64, and this used to hand out 8-aligned blocks that bx's block allocator
// asserts against in debug and silently trusts in release (WO-101 stage 5).
namespace {
// bgfx's own bytes, counted by usable size so a free subtracts exactly what the
// matching allocation added (WO-062: what the device settings cost is measured,
// not inferred from the whole Rendering tag).
std::atomic<int64_t> s_deviceLive{0}, s_devicePeak{0};
void deviceCount(int64_t delta) {
    const int64_t now = s_deviceLive.fetch_add(delta, std::memory_order_relaxed) + delta;
    int64_t peak = s_devicePeak.load(std::memory_order_relaxed);
    while (now > peak && !s_devicePeak.compare_exchange_weak(peak, now, std::memory_order_relaxed)) {}
}

struct BgfxMemAllocator final : bx::AllocatorI {
    static constexpr size_t kNatural = bx::PointerAllocator::kDefaultNaturalAlignment;
    void* realloc(void* p, size_t size, size_t align,
                  const char*, uint32_t) override {
        const int64_t before = p ? (int64_t)mem::allocSize(p) : 0;
        if (size == 0) { mem::free(p); deviceCount(-before); return nullptr; }
        const size_t a = align > kNatural ? align : kNatural;
        void* q = p ? mem::realloc(p, size, a)   // keeps the block's tag and `a`
                    : mem::alloc(size, a, mem::Tag::Rendering);
        if (q) deviceCount((int64_t)mem::allocSize(q) - before);
        return q;
    }
};
BgfxMemAllocator s_bgfxAllocator;
} // namespace

namespace rdev {
int64_t deviceHeapLive() { return s_deviceLive.load(std::memory_order_relaxed); }
int64_t deviceHeapPeak() { return s_devicePeak.load(std::memory_order_relaxed); }
} // namespace rdev

bool Renderer::init(void* nwh, int width, int height,
                    flecs::world& editorWorld,
                    AssetRegistry& assets, TextureRegistry& textures, MaterialRegistry& materials,
                    SkeletonRegistry& skeletons) {
    m_editorWorld = &editorWorld;
    m_assets      = &assets;
    // The retained scene (P3a, WO-019): opt-in until something reads it.
    if (const char* e = std::getenv("ENGINE_RENDER_TABLE_DIFF"); e && *e && *e != '0')
        setRetainedTable(true, true);
    else if (const char* t = std::getenv("ENGINE_RENDER_TABLE"); t && *t && *t != '0')
        setRetainedTable(true);
    m_textures    = &textures;
    m_materials   = &materials;
    m_skeletons   = &skeletons;

    // ── Single-threaded bgfx, deliberately. MEASURED 2026-08-03. ────────────
    // (Decision record DR-0008.)
    // Calling renderFrame() BEFORE init tells bgfx not to spawn a render thread;
    // bgfx::frame() then renders inline on this thread.
    //
    // The old note here said a render thread "races with platform data / a null
    // window". That does not reproduce: the window handle is passed through the
    // Init struct below, before bgfx::init, which is the documented-safe order.
    // Removing this call runs 600 frames without a crash. What it DOES do is
    // worse and less obvious, over three runs of `engine_host --frames 600`:
    //
    //             mean cadence        fps            worst frame
    //   1 thread  8.36/8.33/8.33 ms   119.6/120/120  30.3/16.0/20.2 ms
    //   2 threads 10.17/8.39/10.18    98.3/119.1/98.3  1008.0/41.0/1008.4 ms
    //
    // Two of three multithreaded runs stall for ~1 SECOND. That is not bgfx's
    // API semaphore giving up (its timeout is 5000 ms); the round ~1 s and the
    // "blocked waiting for next drawable" stack from an earlier Instruments
    // capture both point at Metal drawable acquisition starving once submit and
    // render are pipelined.
    //
    // And even the clean run buys nothing: this engine's per-frame CPU work is
    // 0.38 ms against an 8.33 ms display period, so there is no submit cost to
    // overlap with rendering. Pipelining also adds a frame of latency by
    // construction (bgfx::frame waits on the render thread, which renders the
    // PREVIOUS frame) — directly against the motion-to-photon budget this engine
    // is being built for.
    //
    // REVISIT WHEN, and not before: FrameStatsChannel's `work` approaches the
    // frame period — i.e. when the main thread's own CPU work caps the frame
    // rate instead of the display. Today `present` is 95% of the frame. With a
    // render thread the numbers to watch are RenderStats' waitSubmit/waitRender,
    // which read 0 in single-threaded mode and were 3.07/7.66 ms in the
    // experiment: both threads mostly waiting, because neither is the bottleneck.
    bgfx::renderFrame();

    // A windowed platform with no window is not a state bgfx can be handed: in
    // single-threaded mode it fails later and more confusingly, and it is the one
    // half of the old comment above that described a real hazard. Fail here,
    // where the message can name the cause.
    if (!nwh && !m_offscreen) {
        LOG_ERROR("Renderer", "init called with a null native window handle — the "
                              "platform reports it supports rendering but produced "
                              "no window. Refusing to initialise bgfx.");
        return false;
    }

    // ── The backend (WO-089): the project's order, and nothing past it ──────
    // bgfx, asked for one backend, falls back through every other it was built
    // with when that one fails, down to Noop, and says so only in a trace. So
    // each attempt checks which backend bgfx actually made, and undoes it if it
    // was not the one asked for. The order is the only fallback (DR-0037).
    m_initError.clear();
    m_backendName.clear();
    std::vector<std::string> order = m_device.backendOrder;
    std::string chosenBy = m_device.orderChosenBy;
    if (order.empty()) {   // a renderer made outside the runtime: this platform's order
#if defined(__APPLE__)
        order = {"metal"};
#elif defined(_WIN32)
        order = {"d3d12"};
#else
        order = {"vulkan"};
#endif
        chosenBy = "the renderer's own default";
    }
    bgfx::RendererType::Enum supported[bgfx::RendererType::Count];
    const uint8_t nSupported = bgfx::getSupportedRenderers(bgfx::RendererType::Count, supported);
    bool afterShutdown = false;
    const rhisel::TryResult tried = rhisel::tryInOrder(order, chosenBy, [&](const std::string& b) -> std::string {
        bgfx::RendererType::Enum type;
        if      (b == "d3d12")    type = bgfx::RendererType::Direct3D12;
        else if (b == "d3d11")    type = bgfx::RendererType::Direct3D11;
        else if (b == "vulkan")   type = bgfx::RendererType::Vulkan;
        else if (b == "metal")    type = bgfx::RendererType::Metal;
        else if (b == "opengl")   type = bgfx::RendererType::OpenGL;
        else if (b == "gles")     type = bgfx::RendererType::OpenGLES;
        else return "this renderer has no " + b + " backend";
        bool built = false;
        for (uint8_t i = 0; i < nSupported; ++i) built = built || supported[i] == type;
        if (!built) return "not compiled into this build";
        // Single-threaded again (see above), but only after a shutdown: that
        // clears bgfx's flag, while a failed init keeps it and a second call
        // would trip bgfx's render-thread check.
        if (afterShutdown) { bgfx::renderFrame(); afterShutdown = false; }
        bgfx::Init init;
        init.allocator = &s_bgfxAllocator;   // Rendering heap (see above)
        init.type              = type;
        init.swapChain.nwh     = nwh;
        // Offscreen (setOffscreen): no swap chain at all, only the views'
        // own targets. bgfx's headless mode, as the libgui conformance test uses.
        init.swapChain.width   = m_offscreen ? 0u : (uint32_t)width;
        init.swapChain.height  = m_offscreen ? 0u : (uint32_t)height;
        init.reset             = resetFlags();
        // No depth on the swap chain: nothing drawn into the back buffer tests
        // depth (the output pass, game UI and editor UI write colour only; 3D
        // draws into the views' own targets). bgfx's default, D24S8, is a
        // full-window surface that was never read: 11.5 MB at 1920x1200 on
        // Metal, where it is Depth32Float_Stencil8. A reset or a tool window's
        // swap chain leaves the format at Count, which takes this one.
        init.swapChain.formatDepthStencil = bgfx::TextureFormat::Count;
        // ── Sized for what this host draws (WO-062) ─────────────────────────
        // ONE encoder: the engine submits from the main thread only (DR-0008,
        // single-threaded bgfx), and the editor's ImGui pass begins its encoder
        // there too. bgfx's default is 8 in a multithreaded build.
        init.limits.maxEncoders        = 1;
        // The transient pools' FLOOR. They grow on demand within a frame and
        // shrink again after quiet frames, but never below this, so bgfx's
        // defaults (6 MB vertex + 2 MB index, twice: submit and render frames)
        // were 16 MB an empty game held for nothing. The host says what it
        // needs; see setTransientReserve().
        init.limits.minTransientVbSize = m_transientVbReserve;
        init.limits.minTransientIbSize = m_transientIbReserve;
        if (!bgfx::init(init)) return "no device: bgfx could not initialise it";
        if (bgfx::getRendererType() != type) {
            const std::string made = bgfx::getRendererName(bgfx::getRendererType());
            bgfx::shutdown();
            afterShutdown = true;
            return "no device: it failed, and bgfx fell back to " + made + " on its own";
        }
        return {};
    });
    for (const rhisel::Attempt& a : tried.failed)
        LOG_WARN("Renderer", "graphics backend %s not used: %s", a.backend.c_str(), a.whyNot.c_str());
    if (!tried.ok()) {
        m_initError = tried.refusal;
        LOG_ERROR("Renderer", "%s", m_initError.c_str());
        return false;
    }
    m_backendName = tried.used;
    LOG_INFO("Renderer", "graphics backend: %s (%s: %s)", tried.used.c_str(), chosenBy.c_str(),
             [&] { std::string s; for (const std::string& b : order) s += (s.empty() ? "" : ", ") + b; return s; }().c_str());
    m_backW = width; m_backH = height;

    // ── The device's capabilities, against the manifest's (WO-089) ──────────
    {
        const bgfx::Caps* caps = bgfx::getCaps();
        std::set<std::string> have;
        if (caps->supported & BGFX_CAPS_INDEX32)          have.insert("index32");
        if (caps->supported & BGFX_CAPS_COMPUTE)          have.insert("compute");
        // bgfx API 159 raised its renderer baseline and removed the caps every
        // backend now has: instancing, 2D texture arrays and 3D textures among
        // them. A device bgfx initialises has them, so the manifest's names stay
        // and are simply always met.
        have.insert("instancing");
        have.insert("texture_2d_array");
        if (caps->formats[bgfx::TextureFormat::D32F] & BGFX_CAPS_FORMAT_TEXTURE_FRAMEBUFFER)
            have.insert("depth_d32f");
        if (caps->formats[bgfx::TextureFormat::RGBA16F] & BGFX_CAPS_FORMAT_TEXTURE_FRAMEBUFFER)
            have.insert("render_rgba16f");
        if (caps->formats[bgfx::TextureFormat::RGBA16F] & BGFX_CAPS_FORMAT_TEXTURE_3D)
            have.insert("texture3d_rgba16f");
        const rhisel::CapResult cr = rhisel::checkDevice(m_device.decl, have);
        if (!cr.ok()) {
            m_initError = cr.refusal("forward-bgfx", m_backendName);
            LOG_ERROR("Renderer", "%s", m_initError.c_str());
            bgfx::shutdown();
            return false;
        }
        // Each fallback's own pass says what it does instead (OutputPass, the
        // opaque pass); this is the one line that lists them all at startup.
        for (const std::string& c : cr.fellBack)
            LOG_WARN("Renderer", "device capability '%s' missing on %s: the renderer's fallback is used",
                     c.c_str(), m_backendName.c_str());
    }
    // Open the asset path's upload seam. Until this, gpu::create* returns
    // invalid handles and gpu::copy returns null, so a headless process can
    // parse assets without ever reaching a driver (render/gpu.h).
    gpu::setDeviceAvailable(true);

    // The output pass BEFORE the targets: it decides the HDR target's format
    // from the device caps, and createSceneFB needs that answer.
    m_output = std::make_unique<OutputPass>();
    m_output->create();

    // ── Colour stage C: an extended-range backbuffer, if asked and possible ──
    // Done AFTER init rather than through init.swapChain.formatColor: the caps
    // that say whether this backend can PRESENT RGBA16F are only known once the
    // device exists, and bgfx asserts on a reset to a format it cannot present.
    if (m_wantHdrBackbuffer) {
        const bool canPresent =
            0 != (bgfx::getCaps()->formats[bgfx::TextureFormat::RGBA16F]
                  & BGFX_CAPS_FORMAT_TEXTURE_BACKBUFFER);
        if (canPresent) {
            bgfx::SwapChain sc;
            sc.width       = (uint32_t)width;
            sc.height      = (uint32_t)height;
            sc.formatColor = bgfx::TextureFormat::RGBA16F;
            bgfx::reset(resetFlags(), &sc);
            m_hdrBackbuffer = true;
            LOG_INFO("Renderer", "HDR output: RGBA16F backbuffer (extended linear)");
        } else {
            LOG_WARN("Renderer", "HDR output requested, but this backend cannot "
                     "present RGBA16F — staying on the SDR swapchain");
        }
    }

    // The editor's scene-view targets are NOT made here (WO-050): 14 MB at
    // 1280x720 that a game, which renders to the backbuffer, never draws.
    // renderScene creates them on first use; the editor's resize calls
    // createSceneFB directly.
    m_sceneW = width; m_sceneH = height;

    static const uint8_t kFlatNorm[4] = {128, 128, 255, 255};
    m_flatNormalTex = gpu::fromBgfx(bgfx::createTexture2D(1, 1, false, 1,
        bgfx::TextureFormat::RGBA8, 0, bgfx::copy(kFlatNorm, 4)));

    static const uint32_t kWhite = 0xFFFFFFFFu;
    m_whiteTex = gpu::fromBgfx(bgfx::createTexture2D(1, 1, false, 1,
        bgfx::TextureFormat::RGBA8, 0, bgfx::makeRef(&kWhite, 4)));

    // Partitioned on ChildOf — see the declarations in renderer.h for why.
    m_itemQuery = editorWorld.query_builder<const Transform, const MeshRenderer,
                                            const PrevTransform*,
                                            const SkinnedMesh*,
                                            const LodMesh*>()
                      .without(flecs::ChildOf, flecs::Wildcard).build();
    m_childItemQuery = editorWorld.query_builder<const Transform, const MeshRenderer,
                                                 const PrevTransform*,
                                                 const SkinnedMesh*,
                                                 const LodMesh*>()
                      .with(flecs::ChildOf, flecs::Wildcard).build();
    m_lightQuery = editorWorld.query_builder<const Transform, const Light>().build();

    // Before the pipeline attaches: onAttach() asks for programs.
    m_shaderLib = std::make_unique<ShaderLibrary>();
    m_shaderLib->setSearchRoot(m_shaderCacheRoot);   // may be empty until openProject

    if (!m_pipeline) {
        auto fp = std::make_unique<ForwardPipeline>();
        fp->setShadowResolution(m_shadowResolution);   // before onAttach
        m_pipeline = std::move(fp);
    }
    RenderContext rc = makeContext();
    m_pipeline->onAttach(rc);

    m_initialized = true;
    return true;
}

void Renderer::shutdown() {
    if (m_pipeline) m_pipeline->onDetach();
    // After the pipeline released its programs, before bgfx goes down.
    if (m_shaderLib) { m_shaderLib->shutdown(); m_shaderLib.reset(); }
    destroyTargets();
    destroyReadbacks();
    shutdownUi();
    if (m_output) { m_output->destroy(); m_output.reset(); }
    gpu::destroy(m_flatNormalTex);
    gpu::destroy(m_whiteTex);
    // Close the seam BEFORE bgfx goes down, so a resource destroyed later —
    // registries outlive the device on some teardown paths — becomes a no-op
    // instead of a call into a dead bgfx.
    gpu::setDeviceAvailable(false);
    LOG_INFO("Renderer", "bgfx heap: %.2f MB live at shutdown, %.2f MB peak "
             "(transient floor %u KB vertex, %u KB index)",
             rdev::deviceHeapLive() / 1048576.0, rdev::deviceHeapPeak() / 1048576.0,
             m_transientVbReserve >> 10, m_transientIbReserve >> 10);
    bgfx::shutdown();
    m_initialized = false;
}

// FLIP_AFTER_RENDER: a frame is presented at the end of its own render, not at
// the start of the next one. The default held each picture back a frame (a
// frame of latency), and a frame drawn before the loop went still reached the
// screen only when another was drawn.
uint32_t Renderer::resetFlags() const {
    return BGFX_RESET_FLIP_AFTER_RENDER | (m_vsync ? BGFX_RESET_VSYNC : BGFX_RESET_NONE);
}

void Renderer::setVsync(bool on) {
    if (on == m_vsync) return;
    m_vsync = on;
    if (m_initialized && m_backW > 0 && m_backH > 0) resize(m_backW, m_backH);
}

void Renderer::resize(int w, int h) {
    m_backW = w; m_backH = h;
    m_blankFrames = kBlankFrames;   // new buffers: nothing is in them
    // The FORMAT goes with the reset: a field left at its neutral value (Count)
    // keeps what the swap chain has, so this would keep RGBA16F on its own, but
    // naming it says an HDR window must never drop to an 8-bit swapchain the
    // first time someone drags its corner.
    bgfx::SwapChain sc;
    sc.width       = (uint32_t)w;
    sc.height      = (uint32_t)h;
    sc.formatColor = m_hdrBackbuffer ? bgfx::TextureFormat::RGBA16F
                                     : bgfx::TextureFormat::Count;
    bgfx::reset(resetFlags(), &sc);
    // The standalone game's HDR target follows the backbuffer; ensureBackHdrFB
    // notices the size mismatch and recreates it on the next frame.
}

void Renderer::submitDraw(MeshHandle mesh, MaterialHandle material,
                          const float model[16]) {
    if (!mesh.valid() || !model) return;
    // LOCKED, because the caller may be a job. The same commit that added this
    // also handed kits `engineJobsParallelFor`, and the documented use case is a
    // kit's particle system — so submitting from worker threads is the expected
    // pattern, not an abuse. An unlocked push_back there is a torn size plus a
    // reallocation racing every other worker's write. The cost is one
    // uncontended lock per SUBMITTED MESH, which is nothing beside the draw it
    // becomes; this is not the per-item hot path that made SkinPalettePool go
    // lock-free.
    std::lock_guard<std::mutex> lk(m_externalMtx);
    // A hard cap, because this list is filled by code the engine does not own.
    // A kit with a runaway loop would otherwise grow it without bound inside a
    // single frame. Latched, like every other renderer diagnostic.
    if (m_externalDraws.size() >= kMaxExternalDraws) {
        ++m_externalDropped;
        if (!m_warnedExternalCeiling) {
            m_warnedExternalCeiling = true;
            LOG_ERROR("Renderer", "submitDraw ceiling reached (%u) — further "
                      "submissions this frame are DROPPED and the frame is "
                      "incomplete. A caller is submitting without bound.",
                      (unsigned)kMaxExternalDraws);
        }
        return;
    }
    ExternalDraw ed;
    ed.mesh     = mesh;
    ed.material = material;
    std::memcpy(&ed.model, model, sizeof(float) * 16);
    m_externalDraws.push_back(ed);
}

// Per-frame reset that needs NO DEVICE, so the headless runtime can call it too.
//
// It used to live in frame(), beside bgfx::frame() — and the runtime calls that
// only when it has a window (`if (!m_headless)`), while binding the draw-submit
// API unconditionally. So on a dedicated server every submission accumulated for
// the life of the process: nothing cleared the list and nothing ever drew it.
// ~480 KB/s at 100 submissions a tick. The comment claiming "headless is a no-op"
// was reasoning about the API binding, not about this list.
void Renderer::endFrame() {
    m_uiFrame = nullptr;   // a frame not presented drops its UI, as its draws
    std::lock_guard<std::mutex> lk(m_externalMtx);
    // Cleared at the END of the frame, not before extraction: every view built
    // this frame must see the same submissions, and the caller submits before
    // the frame is drawn. Clearing at extraction would give the game view an
    // empty list whenever the scene view extracted first.
    m_externalDraws.clear();
    m_externalDropped = 0;
    m_warnedExternalCeiling = false;   // one report per frame, not per process
    ++m_frameNo;   // the retained scene's fence clock (render_scene.h)
}

uint32_t Renderer::submittedDrawCount() const {
    std::lock_guard<std::mutex> lk(m_externalMtx);
    return (uint32_t)m_externalDraws.size();
}

uint32_t Renderer::droppedExternalDraws() const {
    std::lock_guard<std::mutex> lk(m_externalMtx);
    return m_externalDropped;
}

void Renderer::frame() {
    drawUi();   // a game's UI, over this frame's views (it counts as one drawn)
    // When views stop rendering, the back buffer is cleared for a few frames
    // and then left alone: an empty game presents nothing (WO-061, DR-0040; the
    // frame limiter holds the rate). Several, because the swap chain rotates
    // between buffers and D3D12 presents them even when nothing was drawn, so
    // each one must lose the last picture.
    if (m_viewRendered) m_blankFrames = kBlankFrames;
    else if (m_blankFrames > 0 && m_initialized && !m_offscreen) {   // offscreen: no back buffer
        --m_blankFrames;
        bgfx::setViewFrameBuffer(kBgView, BGFX_INVALID_HANDLE);
        bgfx::setViewClear(kBgView, BGFX_CLEAR_COLOR, 0x000000ff);
        bgfx::setViewRect(kBgView, 0, 0, (uint16_t)m_backW, (uint16_t)m_backH);
        bgfx::touch(kBgView);
    }
    m_viewRendered = false;
    m_bgfxFrame = bgfx::frame();
    // A view drawn since the last flip has now been presented: readPixels may copy it.
    for (size_t v = 0; v < m_drawnThisFrame.size(); ++v)
        if (m_drawnThisFrame[v]) { ++m_presented[v]; m_drawnThisFrame[v] = false; }
    endFrame();
}

bool Renderer::homogeneousDepth() const {
    return bgfx::getCaps()->homogeneousDepth;
}
