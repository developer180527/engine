// ── Renderer: render targets and the view entry points ───────────────────────
//
// ONE concern: WHERE a frame lands. Three offscreen/backbuffer targets, their
// creation and destruction, and the three public calls that each pick a target,
// build a view over a world, and hand it to the pipeline.
//
// The entry points live with the targets rather than with the device because
// choosing a target IS all they do — the identical tail of every one of them is
// `buildView` (SceneExtractor::build) then `m_pipeline->render`. Their differences are
// three lines of RenderTarget each, which is only visible when they sit together.
#include "render/renderer.h"


#include <bgfx/bgfx.h>
#include "render/gpu_bgfx.h"   // toBgfx / fromBgfx — renderer-internal
#include "render/renderer/output_pass.h"

#include "core/logger.h"

#include <cmath>
#include <cstring>

// The views' depth: 32-bit float, no stencil. Nothing in the renderer uses
// stencil, and D24S8 has no Apple GPU format, so Metal made it
// Depth32Float_Stencil8: 5 bytes a pixel for the 4 used. D24S8 only where a
// backend cannot render to D32F.
// Asked each time (a target is made rarely): the backend can change across a
// shutdown and init.
static bgfx::TextureFormat::Enum viewDepthFormat() {
    return bgfx::isTextureValid(0, false, 1, bgfx::TextureFormat::D32F, BGFX_TEXTURE_RT)
        ? bgfx::TextureFormat::D32F : bgfx::TextureFormat::D24S8;
}

// A colour attachment plus an optional depth attachment, as one framebuffer.
// Returns false — having destroyed whatever it made — if any piece failed, so a
// caller can skip a view for a frame instead of asserting in createFrameBuffer.
static bool makeTarget(uint16_t w, uint16_t h, bgfx::TextureFormat::Enum colourFmt,
                       bool withDepth, gpu::TextureHandle& colour,
                       gpu::TextureHandle& depth, gpu::FrameBufferHandle& fb) {
    colour = gpu::fromBgfx(bgfx::createTexture2D(w, h, false, 1, colourFmt,
                                                 BGFX_TEXTURE_RT));
    if (withDepth)
        depth = gpu::fromBgfx(bgfx::createTexture2D(w, h, false, 1,
            viewDepthFormat(), BGFX_TEXTURE_RT));
    if (!colour.valid() || (withDepth && !depth.valid())) {
        gpu::destroy(colour);
        gpu::destroy(depth);
        return false;
    }
    bgfx::TextureHandle att[2] = { gpu::toBgfx(colour), gpu::toBgfx(depth) };
    fb = gpu::fromBgfx(bgfx::createFrameBuffer(withDepth ? 2 : 1, att, false));
    return fb.valid();
}

void Renderer::destroyTargets() {
    // HDR and display halves both, for every view. A target forgotten rather
    // than destroyed leaks one set per resize (see below), and colour stage A
    // doubled how many there are to forget.
    gpu::destroy(m_sceneHdrFB);
    gpu::destroy(m_sceneHdrTex);
    gpu::destroy(m_sceneFB);
    gpu::destroy(m_sceneColorTex);
    gpu::destroy(m_sceneDepthTex);
    // The game FB must be DESTROYED, not just forgotten: forgetting the handles
    // leaked an FB + two textures per resize, and a continuous Scene View drag
    // exhausted the backend texture pool (handle 65535 / "Invalid texture
    // attachment" crash). bgfx::reset() never invalidates user-created handles,
    // so destroying here is safe.
    gpu::destroy(m_gameHdrFB);
    gpu::destroy(m_gameHdrTex);
    gpu::destroy(m_gameFB);
    gpu::destroy(m_gameColorTex);
    gpu::destroy(m_gameDepthTex);
    m_gameFbW = m_gameFbH = 0;
    gpu::destroy(m_backHdrFB);
    gpu::destroy(m_backHdrTex);
    gpu::destroy(m_backHdrDepthTex);
    m_backHdrW = m_backHdrH = 0;
    // No explicit invalidation any more: gpu::destroy nulls the handle it is
    // given, which is why a double destroy here is a no-op rather than a
    // use-after-free of a recycled slot.
}

void Renderer::createSceneFB(int w, int h) {
    // Drops the game FB too — it follows the scene FB size, so ensureGameFB
    // recreates it at the new one.
    destroyTargets();
    m_sceneW = w; m_sceneH = h;
    // Before init() there is no device and no output pass to say which format
    // the HDR half takes; init() calls this again once both exist.
    if (!m_output) return;

    const uint16_t W = (uint16_t)w, H = (uint16_t)h;
    // The pipeline's target: linear light, float where the backend allows, with
    // the depth buffer. Then the DISPLAY target the output pass encodes into —
    // colour only, RGBA8, and the texture sceneColorTexture() hands the editor.
    bool ok = makeTarget(W, H, m_output->hdrFormat, /*depth*/ true,
                         m_sceneHdrTex, m_sceneDepthTex, m_sceneHdrFB);
    gpu::TextureHandle noDepth;
    ok = ok && makeTarget(W, H, bgfx::TextureFormat::RGBA8, /*depth*/ false,
                          m_sceneColorTex, noDepth, m_sceneFB);
    if (!ok) {
        LOG_ERROR("Renderer", "scene framebuffer %dx%d could not be created", w, h);
        destroyTargets();
    }

    bgfx::setViewFrameBuffer(kSceneView, gpu::toBgfx(m_sceneHdrFB));
    bgfx::setViewRect(kSceneView, 0, 0, W, H);
    // Target size: HDR colour (RGBA16F = 8 B/px) + depth (D32F, 4) + display
    // (RGBA8, 4). Colour stage A added the display half and doubled the colour
    // half, so this is +8 B/px per view over the old single RGBA8 target —
    // worth knowing on the Intel UHD 630's 128 MB budget.
    LOG_INFO("Renderer", "scene framebuffer %dx%d (%.1f MB incl. HDR + display)",
             w, h, (double)w * h *
                 ((m_output->hdrFormat == bgfx::TextureFormat::RGBA16F ? 8 : 4) + 4 + 4)
                 / (1024.0 * 1024.0));
}

// Lazily created, because the editor only needs it once something asks for a
// game view, at the game view's size (the scene's unless setGameViewSize gave
// one), and remade when that changes. Returns false if it could not be made,
// and callers must then skip the view for this frame.
bool Renderer::ensureGameFB() {
    if (!m_output) return false;
    const int w = gameViewW(), h = gameViewH();
    if (w <= 0 || h <= 0) return false;
    if (m_gameFB.valid() && m_gameHdrFB.valid() && m_gameFbW == w && m_gameFbH == h) return true;
    // Destroyed, not forgotten (destroyTargets says why).
    gpu::destroy(m_gameHdrFB); gpu::destroy(m_gameHdrTex);
    gpu::destroy(m_gameFB);    gpu::destroy(m_gameColorTex);
    gpu::destroy(m_gameDepthTex);
    m_gameFbW = m_gameFbH = 0;

    const uint16_t W = (uint16_t)w, H = (uint16_t)h;
    gpu::TextureHandle noDepth;
    const bool ok =
        makeTarget(W, H, m_output->hdrFormat, /*depth*/ true,
                   m_gameHdrTex, m_gameDepthTex, m_gameHdrFB)
        && makeTarget(W, H, bgfx::TextureFormat::RGBA8, /*depth*/ false,
                      m_gameColorTex, noDepth, m_gameFB);
    if (!ok) {
        gpu::destroy(m_gameHdrFB); gpu::destroy(m_gameHdrTex);
        gpu::destroy(m_gameFB);    gpu::destroy(m_gameColorTex);
        gpu::destroy(m_gameDepthTex);
        return false;
    }
    m_gameFbW = w; m_gameFbH = h;
    return true;
}

bool Renderer::ensureBackHdrFB() {
    if (!m_output) return false;
    if (m_backHdrFB.valid() && m_backHdrW == m_backW && m_backHdrH == m_backH)
        return true;
    gpu::destroy(m_backHdrFB);
    gpu::destroy(m_backHdrTex);
    gpu::destroy(m_backHdrDepthTex);
    if (!makeTarget((uint16_t)m_backW, (uint16_t)m_backH, m_output->hdrFormat,
                    /*depth*/ true, m_backHdrTex, m_backHdrDepthTex, m_backHdrFB))
        return false;
    m_backHdrW = m_backW; m_backHdrH = m_backH;
    return true;
}

void Renderer::renderScene(const float view[16], const float proj[16]) {
    // Made on first use (WO-050), at the size init() or the editor last gave.
    if (!m_sceneHdrFB.valid() && m_sceneW > 0 && m_sceneH > 0) createSceneFB(m_sceneW, m_sceneH);
    if (!m_sceneHdrFB.valid()) return;

    RenderTarget target;
    target.fb         = m_sceneHdrFB;
    target.w          = (uint16_t)m_sceneW;
    target.h          = (uint16_t)m_sceneH;
    // The editor's grey, as the sRGB colour it was always meant to be; the
    // pipeline decodes clear colours into the linear target (opaque_pass.cpp).
    target.clearColor = { 0.102f, 0.102f, 0.102f, 1.0f };
    target.clearFlags = gpu::kClearColor | gpu::kClearDepth;

    RenderView    rv = buildView(*m_editorWorld, view, proj, target, kSceneView);
    RenderContext rc = makeContext();
    m_pipeline->render(rv, rc);
    m_output->submit(kSceneOutputView, gpu::toBgfx(m_sceneHdrTex),
                     gpu::toBgfx(m_sceneFB), target.w, target.h,
                     m_display[(size_t)DisplayView::Scene]);
    m_drawnThisFrame[(size_t)DisplayView::Scene] = true;
}

void Renderer::renderGameView(const float view[16], const float proj[16],
                              const float clearColor[4], flecs::world* gameWorld) {
    if (!ensureGameFB()) return;

    RenderTarget target;
    target.fb         = m_gameHdrFB;
    target.w          = (uint16_t)m_gameFbW;
    target.h          = (uint16_t)m_gameFbH;
    target.clearColor = { clearColor[0], clearColor[1], clearColor[2], clearColor[3] };
    target.clearFlags = gpu::kClearColor | gpu::kClearDepth;

    flecs::world& world = gameWorld ? *gameWorld : *m_editorWorld;
    RenderView    rv = buildView(world, view, proj, target, kGameView);
    RenderContext rc = makeContext();
    m_pipeline->render(rv, rc);
    m_output->submit(kGameOutputView, gpu::toBgfx(m_gameHdrTex),
                     gpu::toBgfx(m_gameFB), target.w, target.h,
                     m_display[(size_t)DisplayView::Game]);
    m_drawnThisFrame[(size_t)DisplayView::Game] = true;
}

void Renderer::renderToBackbuffer(const float view[16], const float proj[16],
                                  const float clearColor[4], flecs::world* world) {
    // No longer straight to the backbuffer: the pipeline renders linear light
    // into an HDR target at backbuffer size, and the output pass encodes it onto
    // the backbuffer — the same two steps the editor's views take, so a shipped
    // game and the editor's game view produce the same pixels.
    if (!ensureBackHdrFB()) return;

    RenderTarget target;
    target.fb         = m_backHdrFB;
    target.w          = (uint16_t)m_backW;
    target.h          = (uint16_t)m_backH;
    target.clearColor = { clearColor[0], clearColor[1], clearColor[2], clearColor[3] };
    target.clearFlags = gpu::kClearColor | gpu::kClearDepth;

    flecs::world& w  = world ? *world : *m_editorWorld;
    RenderView    rv = buildView(w, view, proj, target, kGameView);
    RenderContext rc = makeContext();
    m_pipeline->render(rv, rc);
    m_output->submit(kBackOutputView, gpu::toBgfx(m_backHdrTex),
                     BGFX_INVALID_HANDLE, target.w, target.h,
                     m_display[(size_t)DisplayView::Backbuffer]);
}

bool Renderer::makeSurfaceTarget(uint16_t w, uint16_t h, gpu::FrameBufferHandle windowFB, SurfaceTarget& out) {
    out = SurfaceTarget{};
    if (!m_output || w == 0 || h == 0) return false;
    bool ok = makeTarget(w, h, m_output->hdrFormat, /*depth*/ true, out.hdrTex, out.depthTex, out.hdrFB);
    if (windowFB.valid()) {
        out.fb = windowFB;
        out.window = true;
    } else {
        gpu::TextureHandle noDepth;
        ok = ok && makeTarget(w, h, bgfx::TextureFormat::RGBA8, /*depth*/ false, out.colorTex, noDepth, out.fb);
    }
    if (!ok) {
        destroySurfaceTarget(out);
        return false;
    }
    out.w = w;
    out.h = h;
    return true;
}

void Renderer::destroySurfaceTarget(SurfaceTarget& t) {
    gpu::destroy(t.hdrFB);
    gpu::destroy(t.hdrTex);
    gpu::destroy(t.depthTex);
    if (!t.window) {
        gpu::destroy(t.fb);
        gpu::destroy(t.colorTex);
    }
    t = SurfaceTarget{};
}

void Renderer::renderToSurface(const SurfaceView& v, flecs::world& world, SurfaceTarget& t, gpu::ViewId base,
                               gpu::ViewId output) {
    if (!m_output || !t.hdrFB.valid() || !t.fb.valid()) return;
    RenderTarget target;
    target.fb = t.hdrFB;
    target.x = v.w ? v.x : 0;
    target.y = v.w ? v.y : 0;
    target.w = v.w ? v.w : t.w;
    target.h = v.w ? v.h : t.h;
    // The pipeline takes a clear colour sRGB-encoded and decodes it into the
    // linear target (opaque_pass.cpp); a view's is linear already.
    auto enc = [](float c) {
        c = c < 0.0f ? 0.0f : c;
        return c <= 0.0031308f ? c * 12.92f : 1.055f * std::pow(c, 1.0f / 2.4f) - 0.055f;
    };
    target.clearColor = {enc(v.clear[0]), enc(v.clear[1]), enc(v.clear[2]), v.clear[3]};
    target.clearFlags = v.clears ? (gpu::kClearColor | gpu::kClearDepth) : gpu::kClearDepth;
    RenderView rv = buildView(world, v.view, v.proj, target, base);
    RenderContext rc = makeContext();
    m_pipeline->render(rv, rc);
    m_output->submitRect(output, gpu::toBgfx(t.hdrTex), gpu::toBgfx(t.fb), target.x, target.y, target.w, target.h,
                         t.w, t.h, v.display);
}

void Renderer::setDisplayTransform(DisplayView view, const DisplayTransform& t) {
    if (view < DisplayView::Count) m_display[(size_t)view] = t;
}

// ── readPixels: the `capture` part on today's renderer (WO-098) ─────────────
// A copy of the view's display target (RGBA8, already sRGB-encoded by the
// output pass) into a CPU-readable texture, on kCaptureView so it runs after
// the encode, then bgfx::read, which lands a few frames later. No call blocks:
// the first asks for a copy and says ENG_NOT_READY, a later one (after frames)
// hands it over. Asked again with nothing newer presented, it hands the same
// pixels back without another copy.
void Renderer::destroyReadbacks() {
    for (Readback& r : m_readback) {
        gpu::destroy(r.tex);
        r.w = r.h = 0;
        r.pending = r.have = false;
    }
}

EngResult Renderer::readPixels(DisplayView view, void* rgba8, uint64_t* size) {
    if (!size) return ENG_ERROR_INVALID_ARGUMENT;
    if (view != DisplayView::Scene && view != DisplayView::Game) return ENG_ERROR_UNSUPPORTED;
    if (!m_initialized) return ENG_NOT_READY;
    const size_t v = (size_t)view;
    const bool game = view == DisplayView::Game;
    const uint16_t W = (uint16_t)(game ? m_gameFbW : m_sceneW), H = (uint16_t)(game ? m_gameFbH : m_sceneH);
    if (W == 0 || H == 0) return ENG_NOT_READY;   // the game view not drawn yet
    const uint64_t need = (uint64_t)W * H * 4u;
    if (!rgba8 || *size < need) { *size = need; return ENG_ERROR_BUFFER_TOO_SMALL; }
    *size = need;
    Readback& r = m_readback[v];

    auto handOver = [&] {
        // OpenGL's textures are stored bottom row first; the contract is top first.
        const bool flip = bgfx::getCaps()->originBottomLeft;
        const size_t row = (size_t)W * 4u;
        uint8_t* out = static_cast<uint8_t*>(rgba8);
        for (uint16_t y = 0; y < H; ++y)
            std::memcpy(out + (size_t)y * row, r.pixels.data() + (size_t)(flip ? H - 1 - y : y) * row, row);
        return ENG_OK;
    };
    if (r.pending) {
        if (m_bgfxFrame < r.readyFrame) return ENG_NOT_READY;
        r.pending = false;
        r.have = true;
        // Just landed: the copy this caller asked for, of the newest frame
        // there was when it asked. Handed over even if more were presented
        // since, or a view drawn every frame could never be read.
        if (r.w == W && r.h == H) return handOver();
    }
    // An older finished copy only while nothing newer has been presented: a
    // caller that draws a new picture and asks again must not get the old one.
    if (r.have && r.w == W && r.h == H && r.presented == m_presented[v]) return handOver();

    const gpu::TextureHandle src = view == DisplayView::Scene ? m_sceneColorTex : m_gameColorTex;
    if (m_presented[v] == 0 || !src.valid()) return ENG_NOT_READY;   // nothing presented yet
    if (r.w != W || r.h != H || !r.tex.valid()) {
        gpu::destroy(r.tex);
        r.tex = gpu::fromBgfx(bgfx::createTexture2D(W, H, false, 1, bgfx::TextureFormat::RGBA8,
                                                    BGFX_TEXTURE_BLIT_DST | BGFX_TEXTURE_READ_BACK));
        if (!r.tex.valid()) return ENG_ERROR_OUT_OF_MEMORY;
        r.w = W; r.h = H;
        r.pixels.assign((size_t)need, 0);
    }
    bgfx::TextureRegion dst, from, back;
    dst.init(gpu::toBgfx(r.tex));
    from.init(gpu::toBgfx(src));
    bgfx::blit(kCaptureView, dst, from);
    back.init(gpu::toBgfx(r.tex));
    r.readyFrame = bgfx::read(back, r.pixels.data());
    r.presented  = m_presented[v];
    r.pending    = true;
    r.have       = false;
    return ENG_NOT_READY;
}

RenderView Renderer::buildView(flecs::world& world, const float view[16],
                               const float proj[16], const RenderTarget& target,
                               gpu::ViewId baseViewId) {
    m_viewRendered = true;
    RenderView rv = m_extract.build(world, view, proj);
    rv.target     = target;
    rv.baseViewId = baseViewId;
    return rv;
}
