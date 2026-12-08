#pragma once
#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>

#include <flecs.h>

#include "core/handle.h"
#include "eng/eng_base.h"   // EngResult, for readPixels
#include "render/gpu.h"
#include "render/display_settings.h"
#include "render/world/lod.h"   // rworld::kMaxLodLevels

class AssetRegistry;
class TextureRegistry;
class MaterialRegistry;
class SkeletonRegistry;
struct IRenderPipeline;
namespace dbg { class DebugDraw; }
struct LibguiUi;   // libgui.h's handle; the UI part below takes it

// How many items last frame's extraction placed at each LOD level, plus how
// many hit a broken chain (a level whose mesh handle does not resolve, which
// falls back to a finer level). `level[0]` counts only entities that HAVE an
// LOD chain and stayed at full detail — items with no chain are not LOD
// decisions and are not counted, so all-zero means "nothing in this scene is
// authored with LODs", not "LOD is broken".
//
// Moved out of Renderer when IRenderer was introduced: a diagnostic the
// interface reports cannot live inside one implementation of it.
struct LodCensus {
    uint32_t level[rworld::kMaxLodLevels] = {};
    uint32_t broken = 0;
    uint64_t trisDrawn = 0;    // triangles the chosen levels submitted
    uint64_t trisFull  = 0;    // triangles level 0 everywhere would submit
    bool empty() const {
        for (uint32_t n : level) if (n) return false;
        return broken == 0;
    }
};

// ── IRenderer — what the runtime is allowed to ask a renderer to do ─────────
//
// EngineRuntime drives rendering through this and never names a concrete
// renderer. Two implementations:
//
//   Renderer      (render/renderer.h)      the real one, owns a GPU device
//   NullRenderer  (render/renderer_null.h) does nothing, correctly
//
// ── Why this exists, since it is NOT for performance ────────────────────────
// This interface has 30 methods. Routing EVERY one of them through a virtual
// once per tick costs ~18 ns — 0.00005% of a 30 Hz server tick
// (docs/rhi/headless.md §1). The real per-tick number is far smaller, since
// most of these are lifecycle and configuration that run at boot or never.
// Nobody should defend or attack this design on speed; the number is noise
// either way, which is the only reason the loose version of it survived review.
//
// It exists because the alternative was `if (!m_headless)` scattered across
// the runtime, and that design has already shipped a defect: `frame()` was
// guarded and `engineDrawSubmitBindRenderer()` was not, so a dedicated server
// filled its draw-submission list forever at ~480 KB/s and nothing ever drew
// it (src/runtime/docs/issues.md, 2026-08-10). One guard present, an adjacent
// one missing, silently. A null object cannot have that bug, because there is
// no guard to forget — the call always happens and always lands somewhere.
//
// ── PURE VIRTUAL ON PURPOSE ─────────────────────────────────────────────────
// Every method here is pure. Adding one is then a COMPILE ERROR until
// NullRenderer implements it, which is what stops the second implementation
// rotting — the hazard design-axioms.md axiom 5 names for the CPU-driven cull
// path. That hazard is about an implementation producing different ANSWERS; a
// do-nothing implementation has no answers to diverge. The exception is the
// three queries whose null value must still be meaningful, marked below.
//
// ── WHAT THIS IS NOT ────────────────────────────────────────────────────────
// It is not a swap point for third-party renderers, and not an ABI. It is a
// null-object seam so one binary can run without a GPU, which is exactly what
// Unreal's `-nullrhi` is for. A LEAN SERVER is a different problem and this
// does not solve it: under a null renderer the real renderer still links and
// still builds draw lists into nothing. That needs a build target that
// excludes the render TUs (docs/contracts/gpu-seam.md, the server link).
struct IRenderer {
    virtual ~IRenderer() = default;

    // ── Lifecycle ──────────────────────────────────────────────────────────
    virtual bool init(void* nwh, int width, int height,
                      flecs::world& editorWorld,
                      AssetRegistry& assets, TextureRegistry& textures,
                      MaterialRegistry& materials,
                      SkeletonRegistry& skeletons) = 0;
    virtual void shutdown() = 0;

    // ── Targets ────────────────────────────────────────────────────────────
    virtual void resize(int w, int h) = 0;
    virtual void createSceneFB(int w, int h) = 0;
    // The Game View's target, in pixels: 0 x 0 (the default) follows the
    // Scene View's. The editor sets it from the game's screen (a fullscreen
    // game's monitor, a fixed window's size, letterboxed into the panel).
    virtual void setGameViewSize(int /*w*/, int /*h*/) {}
    virtual int  gameViewW() const { return sceneW(); }
    virtual int  gameViewH() const { return sceneH(); }
    // The game's screen UI (a submitUi Ui that is not a panel) drawn over the
    // Game View's target instead of the backbuffer: the editor's Play, where
    // the game's screen is that view. Off by default.
    virtual void setScreenUiOnGameView(bool /*on*/) {}

    // ── Configuration ──────────────────────────────────────────────────────
    virtual void setShadowResolution(uint32_t px) = 0;
    // The floor of bgfx's transient vertex and index pools, in bytes. Applied
    // at init(); a call after it changes nothing. The pools grow past it on
    // demand, so this is what an idle frame holds, not a limit (WO-062).
    virtual void setTransientReserve(uint32_t vbBytes, uint32_t ibBytes) = 0;
    virtual void setShaderCacheRoot(const std::filesystem::path& cacheRoot) = 0;
    virtual void setDebugDraw(const dbg::DebugDraw* dd) = 0;
    virtual void setSimAlpha(float a) = 0;

    // ── The frame ──────────────────────────────────────────────────────────
    // frame() presents; endFrame() is the DEVICE-FREE half that resets the
    // external submission list. Both are on the interface and both are called
    // unconditionally: the runtime no longer chooses between them, which is
    // the specific mistake that leaked 480 KB/s.
    virtual void frame() = 0;
    virtual void endFrame() = 0;

    virtual void renderScene(const float view[16], const float proj[16]) = 0;
    virtual void renderGameView(const float view[16], const float proj[16],
                                const float clearColor[4],
                                flecs::world* gameWorld) = 0;
    virtual void renderToBackbuffer(const float view[16], const float proj[16],
                                    const float clearColor[4],
                                    flecs::world* world) = 0;

    // Colour pipeline stage B: exposure, tone mapper and grade for one of the
    // three display outputs. Latched until changed; the default for each is gain
    // 1, PBR Neutral, no LUT. The runtime resolves it from the primary camera's
    // ColourGrading every frame (runtime/services/lut_library.h).
    virtual void setDisplayTransform(DisplayView view, const DisplayTransform& t) = 0;

    // Colour stage C: ask for an extended-range (RGBA16F) backbuffer, BEFORE
    // init(). Honoured only if the backend can present that format; ask
    // hdrBackbufferActive() afterwards for what actually happened. Defaults do
    // nothing, so a renderer without an HDR path is correct by inheritance.
    virtual void requestHdrBackbuffer(bool /*on*/) {}
    // Whether presenting waits for the display. Any time.
    virtual void setVsync(bool /*on*/) {}
    virtual bool vsync() const { return true; }
    virtual bool hdrBackbufferActive() const { return false; }
    // Why init() returned false, by name (WO-089): no backend in the order
    // created a device, or the device lacks a capability the renderer needs.
    // Empty for a renderer that does not say.
    virtual std::string initError() const { return {}; }

    // ── Bring-your-own-system draw submission ──────────────────────────────
    // The ONE method here that is per-DRAW rather than per-frame: kit code
    // calls it from the job pool. Capped at 1 024 a frame, so a virtual costs
    // ~0.7 µs/frame worst case — still noise, but it is the only entry on this
    // interface where swappability.md §1's granularity rule applies at all.
    virtual void submitDraw(MeshHandle mesh, MaterialHandle material,
                            const float model[16]) = 0;

    // ── Queries whose NULL ANSWER MUST STILL BE MEANINGFUL ─────────────────
    // Unlike everything above, "do nothing" is not a valid implementation of
    // these three — a caller uses the value. NullRenderer's answers are chosen
    // and commented there rather than defaulted.
    virtual bool homogeneousDepth() const = 0;
    virtual int  sceneW() const = 0;
    virtual int  sceneH() const = 0;

    // ── Diagnostics ────────────────────────────────────────────────────────
    // Reported through the interface because the editor and engine_host read
    // them off whatever renderer the runtime holds. A null implementation
    // returning "nothing to report" is a correct answer to all of these.
    virtual uint32_t submittedDrawCount() const = 0;
    virtual uint32_t droppedExternalDraws() const = 0;
    virtual const IRenderPipeline* pipeline() const = 0;
    virtual LodCensus lodCensus() const = 0;
    virtual gpu::TextureHandle sceneColorTexture() const = 0;
    virtual gpu::TextureHandle gameColorTex() const = 0;
    // The `capture` part's shape (eng/eng_renderer.h, "capture" 1), on one of
    // this renderer's views: its last presented frame as 8-bit sRGB RGBA, rows
    // top first, width * height * 4 bytes. ENG_ERROR_BUFFER_TOO_SMALL with
    // *size set when the buffer is short (rgba8 may then be null), ENG_NOT_READY
    // until a frame has been presented and while its copy is still on the GPU
    // (ask again after a frame()). A renderer that cannot read back says
    // ENG_ERROR_UNSUPPORTED. Golden-image tests read this (WO-098).
    virtual EngResult readPixels(DisplayView view, void* rgba8, uint64_t* size) = 0;

    // ── World lifetime ─────────────────────────────────────────────────────
    // Drop cached queries against the play-mode world — the runtime calls this
    // when that world is destroyed (sim stop).
    virtual void resetWorldCaches() = 0;

    // ── UI (WO-067, docs/contracts/game-ui.md) ─────────────────────────────
    // A libgui Ui's finished frame, drawn over the backbuffer after every
    // world view. prepareUi once per Ui, before its first frame: false means
    // this renderer draws no UI (the null one, an offscreen device, a build
    // without game UI, or libgui's renderer refused this library), and the
    // caller then builds its frames for nothing. releaseUi before
    // libgui_ui_free. submitUi after libgui_end_frame, on every frame the UI
    // is shown: frame() draws the last one submitted, once, so a frame with
    // no submitUi shows no UI.
    //
    // A panel (a Ui the scene shows on a surface) is prepared with
    // prepareUiPanel instead, at its size in pixels. It returns the id of a
    // material (MaterialRegistry) whose base colour is the panel's texture,
    // for a MeshRenderer's material_override; 0 when this renderer draws no
    // panel. A panel is drawn into its texture on the frames it is submitted,
    // after the scene, so the scene shows it a frame later; between, the
    // texture keeps its picture. releaseUi frees the texture and the material.
    virtual bool prepareUi(LibguiUi* ui) = 0;
    virtual uint32_t prepareUiPanel(LibguiUi* ui, uint16_t width, uint16_t height) = 0;
    virtual void releaseUi(LibguiUi* ui) = 0;
    virtual void submitUi(LibguiUi* ui) = 0;
    // An image every Ui can draw (libgui_painter_image and the rest): width x
    // height RGBA8 pixels, sRGB-encoded with straight alpha, rows top first,
    // copied. Returns libgui's texture index for it; 0 when this renderer
    // draws no UI or holds as many images as it allows. destroyUiImage frees
    // one; a frame still drawing it draws nothing there.
    virtual uint64_t createUiImage(uint16_t width, uint16_t height, const void* rgba) = 0;
    virtual void destroyUiImage(uint64_t image) = 0;
};
