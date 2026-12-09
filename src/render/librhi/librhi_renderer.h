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
// colour and draws one triangle (shaders/triangle.slang, the one wgpu's first
// slice drew, compiled to a metallib as the engine builds); reads its frame
// back in the `capture` shape. A shader the shader cooker cooked for librhi (a
// metallib) can draw in place of the triangle (useShader), its textures a
// material's, reached by bindless index (useMaterial). While it is up the
// asset path's uploads are librhi's (librhi_gpu.h, the upload seam). It draws no scene
// and no UI yet: those methods answer as the null renderer does.
//
// librhi appears in its .cpp only, through librhi's C API (rhi.h).
#include <memory>
#include <string>

#include "render/renderer_interface.h"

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

    void setShadowResolution(uint32_t) override {}
    void setTransientReserve(uint32_t, uint32_t) override {}
    void setShaderCacheRoot(const std::filesystem::path&) override {}
    void setDebugDraw(const dbg::DebugDraw*) override {}
    void setSimAlpha(float) override {}

    // Records, submits and presents the frame, then ends it.
    void frame() override;
    void endFrame() override { m_submitted = 0; }

    void renderScene(const float[16], const float[16]) override {}
    void renderGameView(const float[16], const float[16], const float[4], flecs::world*) override {}
    // Takes the camera's clear colour; no scene is drawn yet.
    void renderToBackbuffer(const float view[16], const float proj[16], const float clear[4],
                            flecs::world* world) override;
    void setDisplayTransform(DisplayView, const DisplayTransform&) override {}

    // Counted and discarded at the frame's end, as the null renderer does,
    // until the forward pipeline's passes are ported.
    void submitDraw(MeshHandle, MaterialHandle, const float[16]) override { ++m_submitted; }

    // librhi's clip space: depth is [0, 1] on every backend.
    bool homogeneousDepth() const override { return false; }
    int sceneW() const override { return int(m_width); }
    int sceneH() const override { return int(m_height); }

    uint32_t submittedDrawCount() const override { return m_submitted; }
    uint32_t droppedExternalDraws() const override { return 0; }
    const IRenderPipeline* pipeline() const override { return nullptr; }
    LodCensus lodCensus() const override { return {}; }
    gpu::TextureHandle sceneColorTexture() const override { return {}; }
    gpu::TextureHandle gameColorTex() const override { return {}; }
    // The window's frame (Backbuffer) or, with no window, the target the
    // frame is drawn into (Scene); any other view is ENG_ERROR_UNSUPPORTED.
    // The first call asks the next frame() to copy what it draws and answers
    // ENG_NOT_READY; a later one answers once the GPU has finished that copy.
    EngResult readPixels(DisplayView view, void* rgba8, uint64_t* size) override;

    void resetWorldCaches() override {}

    // No game UI yet: refused, so the runtime says so (WO-148's port is next).
    bool prepareUi(LibguiUi*) override { return false; }
    uint32_t prepareUiPanel(LibguiUi*, uint16_t, uint16_t) override { return 0; }
    void releaseUi(LibguiUi*) override {}
    void submitUi(LibguiUi*) override {}
    uint64_t createUiImage(uint16_t, uint16_t, const void*) override { return 0; }
    void destroyUiImage(uint64_t) override {}

    void setVsync(bool on) override { m_vsync = on; }
    bool vsync() const override { return m_vsync; }

    // librhi's validation errors and lost devices since init (each also
    // logged), shutdown's included once it has run; a test reads this rather
    // than the log.
    uint32_t gpuErrors() const;
    // The backend librhi chose ("Metal 4", ...): for logs and tests.
    const char* backendName() const;

    // Draws with a cooked shader (feature mask 0, three vertices, no
    // bindings) in place of the built-in triangle's, until the forward
    // pipeline's passes are ported (tests). Refused, by name, unless it was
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
    // The built-in triangle again: no cooked shader, no mesh.
    void useTriangle();

private:
    struct Gpu;                    // librhi's objects, in the .cpp
    std::unique_ptr<Gpu> m_gpu;
    std::string m_initError;
    uint32_t m_width = 0, m_height = 0;
    float m_clear[4] = {0.06f, 0.06f, 0.08f, 1.0f};
    bool m_vsync = true;
    uint32_t m_submitted = 0;
    uint32_t m_errorsAtShutdown = 0;
};
