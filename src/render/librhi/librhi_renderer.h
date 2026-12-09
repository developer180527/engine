#pragma once
// ── LibrhiRenderer — the renderer on librhi, provider `forward-librhi` (WO-090) ─
//
// The third renderer, beside bgfx's and wgpu's (WO-146), chosen per project
// ("renderer": "forward-librhi"). librhi is the engine's bindless GPU API over
// Metal 4, Vulkan 1.3 and D3D12 (third_party/librhi); it is here for what
// WebGPU does not offer (bindless tables, ray tracing, mesh shaders). Ported
// in slices, each one real, onto the seams the wgpu port proved.
//
// What it does today: opens a librhi device and presents into the engine's
// window through librhi_present (a CAMetalLayer on macOS, metal_layer.h), or,
// with no window, draws into a texture of its own; clears to the camera's
// colour and draws the world's scene through the forward pipeline's shadow,
// opaque and output passes (librhi_forward.h: per-draw data read by the draw
// ID, vertices pulled, nothing bound), from the same extraction as bgfx's and
// wgpu's; reads its frame back in the `capture` shape. While it is up the
// asset path's uploads are librhi's (librhi_gpu.h, the upload seam). A game's
// UI, screen and panels, through librhi_ui.h.
//
// For tests, a program in place of the scene (useTriangle, useShader,
// useMaterial, useMesh): the built-in triangle (shaders/triangle.slang), or a
// shader the shader cooker cooked for librhi, with a material's textures and
// a cooked mesh. useScene goes back to the scene.
//
// librhi appears in its .cpp only, through librhi's C API (rhi.h).
#include <memory>
#include <string>

#include "render/display_settings.h"
#include "render/renderer_interface.h"
#include "render/scene_extractor.h"

namespace librhifwd { struct Stats; }

namespace assetlib { struct ShaderAsset; }
struct Material;

struct LibrhiRenderer final : IRenderer {
    LibrhiRenderer();
    ~LibrhiRenderer() override;

    bool init(void* nwh, int width, int height, flecs::world&, AssetRegistry&,
              TextureRegistry&, MaterialRegistry&, SkeletonRegistry&) override;
    void shutdown() override;
    std::string initError() const override { return m_initError; }

    void resize(int w, int h) override;
    void createSceneFB(int, int) override {}

    void setShadowResolution(uint32_t px) override;
    void setTransientReserve(uint32_t, uint32_t) override {}
    void setShaderCacheRoot(const std::filesystem::path&) override {}
    void setDebugDraw(const dbg::DebugDraw* dd) override;
    void setSimAlpha(float a) override { m_extract.setSimAlpha(a); }

    // Records, submits and presents the frame, then ends it.
    void frame() override;
    void endFrame() override { m_extract.endFrame(); }

    void renderScene(const float[16], const float[16]) override {}
    void renderGameView(const float[16], const float[16], const float[4], flecs::world*) override {}
    // The view of `world` (the init world when null) from this camera, drawn
    // by the next frame(), cleared to `clear`.
    void renderToBackbuffer(const float view[16], const float proj[16], const float clear[4],
                            flecs::world* world) override;
    void setDisplayTransform(DisplayView view, const DisplayTransform& t) override;

    // Drawn by every view this frame, as bgfx's and wgpu's (scene_extractor.h).
    void submitDraw(MeshHandle mesh, MaterialHandle material, const float model[16]) override {
        m_extract.submit(mesh, material, model);
    }

    // librhi's clip space: depth is [0, 1] on every backend.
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
    // The first call asks the next frame() to copy what it draws and answers
    // ENG_NOT_READY; a later one answers once the GPU has finished that copy.
    EngResult readPixels(DisplayView view, void* rgba8, uint64_t* size) override;

    void resetWorldCaches() override { m_extract.resetWorldCaches(); }

    // A game's UI (WO-153, docs/contracts/game-ui.md), as wgpu's renderer
    // draws it (librhi_ui.h): the screen UI over the frame, after the output
    // pass; panels into sRGB textures the scene samples, drawn before the
    // scene, so a panel shows this frame's picture. With no window the screen
    // UI is drawn only with setScreenUiOnGameView (the offscreen target is
    // then the game's screen), as bgfx's. Built without game UI, or refused
    // a libgui its shader was not made for: no UI, prepareUi says so.
    bool prepareUi(LibguiUi* ui) override;
    uint32_t prepareUiPanel(LibguiUi* ui, uint16_t width, uint16_t height) override;
    void releaseUi(LibguiUi* ui) override;
    void submitUi(LibguiUi* ui) override;
    uint64_t createUiImage(uint16_t width, uint16_t height, const void* rgba) override;
    void destroyUiImage(uint64_t image) override;
    void setScreenUiOnGameView(bool on) override { m_screenUiOnGameView = on; }
    // As bgfx's and wgpu's renderers allow, so a game behaves the same on all.
    static constexpr uint32_t kMaxUiPanels = 4;
    static constexpr size_t kMaxUiImages = 64;
    // UI passes the last frame drew (the screen's and each panel's), and the
    // draws in them: a test's counters.
    uint32_t uiPassesDrawn() const { return m_uiPasses; }
    uint32_t uiDrawsDrawn() const { return m_uiDraws; }

    void setVsync(bool on) override { m_vsync = on; }
    bool vsync() const override { return m_vsync; }

    // librhi's validation errors and lost devices since init (each also
    // logged), shutdown's included once it has run; a test reads this rather
    // than the log.
    uint32_t gpuErrors() const;
    // The backend librhi chose ("Metal 4", ...): for logs and tests.
    const char* backendName() const;

    // The last frame's forward-pass counts, and its GPU time (the shadow and
    // opaque passes, in milliseconds; negative before one is measured).
    const librhifwd::Stats& forwardStats() const;
    double gpuTimeMs() const;
    uint64_t shadowMapBytes() const;

    // The scene again, after a program (below).
    void useScene() { m_programOnly = false; }

    // Draws with a cooked shader (feature mask 0, three vertices, no
    // bindings) in place of the scene (tests). Refused, by name, unless it was
    // cooked for librhi and has this backend's variant (G3): another
    // renderer's bytes never reach librhi. A pipeline librhi refuses leaves
    // the current one drawing, and is counted in gpuErrors().
    bool useShader(const assetlib::ShaderAsset& shader, std::string* why = nullptr);

    // Hands the shader its material's textures by NAME: each texture the
    // shader declared gets the material's texture of the same name (a loaded
    // one, from the texture registry, uploaded through the upload seam while
    // this renderer held it: librhi_gpu.h), else its fallback ("white",
    // "flatNormal"). What the shader receives is each one's bindless index,
    // in root constants (shaders/librhi/material.slang). A texture that is not
    // this renderer's is refused, not drawn with a fallback.
    bool useMaterial(const Material& material, std::string* why = nullptr);

    // Draws a cooked mesh (indexed) with the current shader, in place of the
    // three vertices a shader reading none draws. Its buffers are the upload
    // seam's (the runtime's loaders made them while this renderer held it);
    // the shader reads the vertices by index through librhi.mesh
    // (shaders/librhi/mesh.slang), the layout the mesh's own cooked flags.
    // Refused, by name: buffers that are not librhi's, more indices than the
    // buffer holds, a mesh lacking an attribute the shader reads (by its
    // semantic). useShader likewise refuses a shader reading one the current
    // mesh lacks. A mesh destroyed later is not drawn.
    bool useMesh(gpu::VertexBufferHandle vbh, gpu::IndexBufferHandle ibh, uint32_t indexCount,
                 std::string* why = nullptr);
    // The built-in triangle in place of the scene: no cooked shader, no mesh.
    void useTriangle();

private:
    struct Gpu;                    // librhi's objects, in the .cpp
    bool makeUi();                       // the UI pass, made on first use; false: no UI here
    void recordProgram(struct RhiCommandList* cl, struct RhiTexture target, uint32_t w, uint32_t h);
    std::unique_ptr<Gpu> m_gpu;
    std::string m_initError;
    uint32_t m_width = 0, m_height = 0;
    float m_clear[4] = {0.06f, 0.06f, 0.08f, 1.0f};
    bool m_vsync = true;
    bool m_programOnly = false;          // useTriangle/useShader/useMesh: no scene
    SceneExtractor m_extract;            // the world -> RenderView, as bgfx's and wgpu's
    flecs::world* m_editorWorld = nullptr;
    MaterialRegistry* m_materials = nullptr;
    DisplayTransform m_display;
    uint32_t m_shadowResolution = 2048;
    const dbg::DebugDraw* m_debugDraw = nullptr;
    uint32_t m_errorsAtShutdown = 0;
    bool m_screenUiOnGameView = false;
    LibguiUi* m_uiFrame = nullptr;       // the screen's Ui, submitted this frame
    uint32_t m_uiPasses = 0, m_uiDraws = 0;
};
