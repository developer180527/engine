#pragma once
// ── WgpuRenderer — the renderer on wgpu, provider `forward-wgpu` (WO-146) ───
//
// The second renderer, beside bgfx's, chosen per project ("renderer":
// "forward-wgpu"); the third is librhi's (WO-090). Ported in slices, each one
// real. It opens a wgpu device and presents into the engine's window (or,
// with no window, into a texture of its own). It draws the world's scene
// through the opaque and output passes (wgpu_forward.h), from the same
// RenderView bgfx's pipeline draws (SceneExtractor), shadows and skinning
// included, and a game's UI (wgpu_ui.h). The editor's views and UI are not
// ported (WO-100, WO-148). Each bgfx assumption goes where the port meets it.
//
// wgpu appears in its .cpp only, through wgpu-native's C API. Every method the
// runtime may call is implemented; what this renderer cannot do yet answers as
// the null renderer does.
#include <atomic>
#include <memory>
#include <string>

#include "render/display_settings.h"
#include "render/renderer_interface.h"
#include "render/scene_extractor.h"

namespace assetlib { struct ShaderAsset; }
namespace wgpufwd { struct Stats; }
struct Material;

struct WgpuRenderer final : IRenderer {
    WgpuRenderer();
    ~WgpuRenderer() override;

    bool init(void* nwh, int width, int height, flecs::world&, AssetRegistry&,
              TextureRegistry&, MaterialRegistry&, SkeletonRegistry&) override;
    void shutdown() override;
    std::string initError() const override { return m_initError; }

    void resize(int w, int h) override;
    void createSceneFB(int, int) override {}

    // The shadow map's edge, project.json's graphics.shadowResolution.
    void setShadowResolution(uint32_t px) override;
    void setTransientReserve(uint32_t, uint32_t) override {}
    void setShaderCacheRoot(const std::filesystem::path&) override {}
    // The engine's debug lines, drawn into the scene each frame while set.
    void setDebugDraw(const dbg::DebugDraw* dd) override;
    void setSimAlpha(float a) override { m_extract.setSimAlpha(a); }

    // Records, submits and presents the frame, then ends it.
    void frame() override;
    void endFrame() override { m_extract.endFrame(); }

    void renderScene(const float[16], const float[16]) override {}
    void renderGameView(const float[16], const float[16], const float[4], flecs::world*) override {}
    // Extracts `world` (the editor world when null), culls and packs it; the
    // next frame() draws it, cleared to `clear`.
    void renderToBackbuffer(const float view[16], const float proj[16], const float clear[4],
                            flecs::world* world) override;
    // The backbuffer's output transform: exposure, tone map, grading LUT and
    // the surface's encoding (the output pass, output.slang).
    void setDisplayTransform(DisplayView view, const DisplayTransform& t) override;

    void submitDraw(MeshHandle mesh, MaterialHandle material, const float model[16]) override {
        m_extract.submit(mesh, material, model);
    }

    // WebGPU's clip space: depth is [0, 1] on every backend.
    bool homogeneousDepth() const override { return false; }
    int sceneW() const override { return int(m_width); }
    int sceneH() const override { return int(m_height); }

    uint32_t submittedDrawCount() const override { return m_extract.submittedCount(); }
    uint32_t droppedExternalDraws() const override { return m_extract.droppedCount(); }
    const IRenderPipeline* pipeline() const override { return nullptr; }
    LodCensus lodCensus() const override { return m_extract.lodCensus(); }
    gpu::TextureHandle sceneColorTexture() const override { return {}; }
    gpu::TextureHandle gameColorTex() const override { return {}; }
    // The window's frame (Backbuffer) or, with no window, the target the
    // frame is drawn into (Scene); any other view is ENG_ERROR_UNSUPPORTED.
    EngResult readPixels(DisplayView view, void* rgba8, uint64_t* size) override;

    void resetWorldCaches() override { m_extract.resetWorldCaches(); }
    // A game's UI (WO-148, docs/contracts/game-ui.md), as bgfx's renderer
    // draws it (wgpu_ui.h): the screen UI over the frame, after the output
    // pass; panels into sRGB textures the scene samples, drawn before the
    // scene, so a panel shows this frame's picture. With no window the screen
    // UI is drawn only with setScreenUiOnGameView (the offscreen target is
    // then the game's screen), as bgfx's. Built without game UI, or refused
    // a libgui its shader was not ported for: no UI, prepareUi says so.
    bool prepareUi(LibguiUi* ui) override;
    uint32_t prepareUiPanel(LibguiUi* ui, uint16_t width, uint16_t height) override;
    void releaseUi(LibguiUi* ui) override;
    void submitUi(LibguiUi* ui) override;
    uint64_t createUiImage(uint16_t width, uint16_t height, const void* rgba) override;
    void destroyUiImage(uint64_t image) override;
    void setScreenUiOnGameView(bool on) override { m_screenUiOnGameView = on; }
    // As bgfx's renderer allows (renderer.h), so a game behaves the same on both.
    static constexpr uint32_t kMaxUiPanels = 4;
    static constexpr size_t kMaxUiImages = 64;
    // UI passes the last frame drew (the screen's and each panel's), and the
    // draws in them: a test's counters.
    uint32_t uiPassesDrawn() const { return m_uiPasses; }
    uint32_t uiDrawsDrawn() const { return m_uiDraws; }

    // Read when the window's surface is configured (init, resize).
    // wgpu's validation errors and device losses since init (each also
    // logged), shutdown's included once it has run; a test reads this rather
    // than the log.
    uint32_t gpuErrors() const;

    // The last scene frame's counts (wgpu_forward.h): what the opaque pass
    // culled, drew and skipped.
    const wgpufwd::Stats& forwardStats() const;
    // The last measured frame's GPU time (the shadow and opaque passes), in ms;
    // negative where the adapter has no timestamps or none is back yet.
    double gpuTimeMs() const;
    // The shadow map's bytes: 0 until a light casts (WO-050).
    uint64_t shadowMapBytes() const;

    // ── One program, in place of the scene (tests) ──────────────────────────
    // useTriangle, useShader and useMesh switch the renderer to drawing one
    // program alone onto the target, cleared to the camera's colour:
    // renderToBackbuffer then takes only the colour, and no scene is
    // extracted. How a cooked shader's refusals and bindings are tested until
    // materials' own shaders draw in the opaque pass. useScene switches back.
    //
    // The built-in triangle: three vertices, no buffers, no bindings.
    void useTriangle();
    void useScene() { m_programOnly = false; }
    // Draws with a cooked shader (feature mask 0) in place of the built-in
    // triangle's. Refused, by name, unless it was cooked for wgpu (G3): a
    // bgfx shader's bytes never reach wgpu. Until the forward pipeline's
    // passes are ported this is the one program it draws.
    bool useShader(const assetlib::ShaderAsset& shader, std::string* why = nullptr);

    // Binds the material's textures to that shader by NAME: each of the
    // shader's texture bindings gets the material's texture of the same name
    // (a loaded one, from the texture registry, uploaded through the seam
    // while this renderer was up), else the fallback. Where a texture lands
    // is this renderer's business, read from the cooked shader; the material
    // only names it (WO-146). A texture that is not this renderer's is
    // refused, not drawn with a fallback.
    bool useMaterial(const Material& material, std::string* why = nullptr);

    // Draws a mesh (indexed) with the current shader, in place of the three
    // vertices a shader reading none draws. Its buffers are the upload seam's
    // (gpu.h), as the runtime's loaders make them from a cooked file while
    // this renderer is up; a handle another renderer made is refused. The
    // vertex layout is the mesh's own cooked flags (mesh_asset.h), the format
    // bgfx reads the same file in; each vertex input the shader's cook
    // recorded is found in it by attribute. A mesh missing one is refused by
    // its semantic, and so is a shader whose input the current mesh lacks.
    bool useMesh(gpu::VertexBufferHandle vbh, gpu::IndexBufferHandle ibh, uint32_t indexCount,
                 std::string* why = nullptr);

    // An extended-range surface (RGBA16Float, linear) when the platform made
    // the window's layer one and the surface offers the format; asked before
    // init, as bgfx's is. hdrBackbufferActive says what happened.
    void requestHdrBackbuffer(bool on) override { m_wantHdr = on; }
    bool hdrBackbufferActive() const override { return m_hdrActive; }

    void setVsync(bool on) override { m_vsync = on; }
    bool vsync() const override { return m_vsync; }

private:
    struct Gpu;                    // wgpu's objects, in the .cpp
    std::unique_ptr<Gpu> m_gpu;
    std::string m_initError;
    uint32_t m_width = 0, m_height = 0;
    float m_clear[4] = {0.06f, 0.06f, 0.08f, 1.0f};
    bool m_vsync = true;
    uint32_t m_errorsAtShutdown = 0;
    SceneExtractor m_extract;           // the world -> RenderView, as bgfx's
    flecs::world* m_editorWorld = nullptr;
    MaterialRegistry* m_materials = nullptr;
    TextureRegistry* m_textures = nullptr;   // a UI panel's texture goes in it
    bool makeUi();                           // the UI pass, made on first use; false: no UI here
    bool m_screenUiOnGameView = false;
    LibguiUi* m_uiFrame = nullptr;           // the screen's Ui, submitted this frame
    uint32_t m_uiPasses = 0, m_uiDraws = 0;
    DisplayTransform m_display;         // the backbuffer's
    bool m_programOnly = false;         // useTriangle/useShader/useMesh: no scene
    uint32_t m_shadowResolution = 2048;
    bool m_wantHdr = false, m_hdrActive = false;
    const dbg::DebugDraw* m_debugDraw = nullptr;
};
