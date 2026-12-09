#pragma once
// ── WgpuRenderer — the renderer on wgpu, provider `forward-wgpu` (WO-146) ───
//
// The second renderer, beside bgfx's, chosen per project ("renderer":
// "forward-wgpu"); the third is librhi's (WO-090). Ported in slices, each one
// real: this one opens a wgpu device, presents into the engine's window (or,
// with no window, into a texture of its own), clears to the camera's colour
// and draws one triangle. It draws nothing of the scene yet: the forward
// pipeline's passes come over one by one, and each bgfx assumption goes where
// the port meets it.
//
// wgpu appears in its .cpp only, through wgpu-native's C API. Every method the
// runtime may call is implemented; what this renderer cannot do yet answers as
// the null renderer does.
#include <atomic>
#include <memory>
#include <string>

#include "render/renderer_interface.h"

namespace assetlib { struct ShaderAsset; }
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

    void setShadowResolution(uint32_t) override {}
    void setTransientReserve(uint32_t, uint32_t) override {}
    void setShaderCacheRoot(const std::filesystem::path&) override {}
    void setDebugDraw(const dbg::DebugDraw*) override {}
    void setSimAlpha(float) override {}

    // Records, submits and presents the frame, then ends it.
    void frame() override;
    void endFrame() override { m_submitted.store(0, std::memory_order_relaxed); }

    void renderScene(const float[16], const float[16]) override {}
    void renderGameView(const float[16], const float[16], const float[4], flecs::world*) override {}
    // Keeps the camera's clear colour for the next frame().
    void renderToBackbuffer(const float view[16], const float proj[16], const float clear[4],
                            flecs::world* world) override;
    void setDisplayTransform(DisplayView, const DisplayTransform&) override {}

    // Counted, not drawn yet: the scene is not ported.
    void submitDraw(MeshHandle, MaterialHandle, const float[16]) override {
        m_submitted.fetch_add(1, std::memory_order_relaxed);
    }

    // WebGPU's clip space: depth is [0, 1] on every backend.
    bool homogeneousDepth() const override { return false; }
    int sceneW() const override { return int(m_width); }
    int sceneH() const override { return int(m_height); }

    uint32_t submittedDrawCount() const override { return m_submitted.load(std::memory_order_relaxed); }
    uint32_t droppedExternalDraws() const override { return 0; }
    const IRenderPipeline* pipeline() const override { return nullptr; }
    LodCensus lodCensus() const override { return {}; }
    gpu::TextureHandle sceneColorTexture() const override { return {}; }
    gpu::TextureHandle gameColorTex() const override { return {}; }
    // The window's frame (Backbuffer) or, with no window, the target the
    // frame is drawn into (Scene); any other view is ENG_ERROR_UNSUPPORTED.
    EngResult readPixels(DisplayView view, void* rgba8, uint64_t* size) override;

    void resetWorldCaches() override {}
    // No UI on this renderer yet: prepareUi says so.
    bool prepareUi(LibguiUi*) override { return false; }
    uint32_t prepareUiPanel(LibguiUi*, uint16_t, uint16_t) override { return 0; }
    void releaseUi(LibguiUi*) override {}
    void submitUi(LibguiUi*) override {}
    uint64_t createUiImage(uint16_t, uint16_t, const void*) override { return 0; }
    void destroyUiImage(uint64_t) override {}

    // Read when the window's surface is configured (init, resize).
    // wgpu's validation errors and device losses since init (each also
    // logged), shutdown's included once it has run; a test reads this rather
    // than the log.
    uint32_t gpuErrors() const;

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
    std::atomic<uint32_t> m_submitted{0};
};
