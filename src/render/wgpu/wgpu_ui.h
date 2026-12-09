#pragma once
// ── wgpu_ui — the wgpu renderer draws libgui's frames (WO-148) ──────────────
//
// What render/ui/libgui_bgfx.h is to bgfx: a game's screen UI and its UI
// panels, drawn from libgui's triangle form (libgui_enable_mesh) with a Slang
// port of ui.wgsl (render/ui/shaders/libgui.slang), the same port as bgfx's
// line for line, so both renderers draw the same vertices the same way.
// init() refuses a libgui the port was not made for (render/ui/libgui_check.h).
//
// Unlike bgfx's, indices are 32-bit and a frame's vertices go up whole: a
// chunk is drawn with its first vertex as the base vertex, so libgui's chunk
// limit is left at its default. Each Ui drawn in a frame gets its own vertex,
// index and uniform buffers (a queue write lands before the whole submit, so
// two Uis in one buffer would draw the second's twice); they are kept and
// grown, never made per frame.
//
// Built only with game UI (ENGINE_WITH_GAME_UI): elsewhere the renderer
// answers "no UI here" and nothing includes this.
#include <webgpu.h>

#include <cstdint>
#include <string>
#include <unordered_map>
#include <vector>

struct LibguiUi;

namespace wgpuui {

class UiPass {
public:
    // Checks the linked libgui, then makes the shader module, the layouts
    // and the sampler. False with `error` naming why; nothing is left made.
    bool init(WGPUDevice device, WGPUQueue queue, std::string& error);
    void shutdown();

    // Once per Ui, before its first frame: switches it to the mesh form and
    // gives it an empty atlas of its own. releaseUi before libgui_ui_free.
    void prepareUi(LibguiUi* ui);
    void releaseUi(LibguiUi* ui);
    bool knows(LibguiUi* ui) const { return m_atlases.count(ui) != 0; }

    // A texture libgui can show (images, viewports): the id to give libgui.
    // The view stays the caller's; releaseTexture before it goes.
    uint64_t registerTexture(WGPUTextureView view);
    void releaseTexture(uint64_t id);

    // What the target does with colour. Screen: a UNORM target shown as it
    // is, libgui's contract. Linear: an sRGB texture the scene samples (a
    // panel) or an extended-range surface: linear colour, which the target
    // encodes or keeps.
    enum class Output : uint8_t { Screen, Linear };

    // At the start of each frame, before any encode: the frame's first Ui
    // takes the first buffers again.
    void beginFrame() { m_cursor = 0; }
    // Records `ui`'s last finished frame into one render pass on `target`
    // (w x h pixels, `format`). `clear` (RGBA, as stored) clears it first;
    // null draws over what it holds. False, recording nothing, for a Ui
    // prepareUi has not seen. Batches naming an unknown texture are skipped.
    bool encode(WGPUCommandEncoder enc, LibguiUi* ui, WGPUTextureView target, WGPUTextureFormat format,
                uint32_t w, uint32_t h, const float* clear, Output output);

    // Draws made by the last encode, and atlas pages uploaded since init:
    // a test's counters.
    uint32_t lastDraws() const { return m_lastDraws; }
    uint32_t atlasUploads() const { return m_atlasUploads; }

private:
    struct AtlasPage {
        WGPUTexture texture = nullptr;
        WGPUTextureView view = nullptr;
        uint32_t size = 0;
        uint64_t version = UINT64_MAX;
    };
    using Atlas = std::vector<AtlasPage>;
    struct Slot {
        WGPUBuffer vertices = nullptr, indices = nullptr, globals = nullptr;
        uint64_t vertexBytes = 0, indexBytes = 0;
        WGPUBindGroup globalsGroup = nullptr;
    };

    void destroyAtlas(Atlas& atlas);
    void uploadAtlas(LibguiUi* ui, Atlas& atlas);
    WGPURenderPipeline pipelineFor(WGPUTextureFormat format);
    WGPUBindGroup textureGroup(WGPUTextureView view);
    void forgetView(WGPUTextureView view);
    bool fit(WGPUBuffer& buffer, uint64_t& have, uint64_t need, WGPUBufferUsage usage, const char* label);

    WGPUDevice m_device = nullptr;
    WGPUQueue m_queue = nullptr;
    WGPUShaderModule m_module = nullptr;
    WGPUBindGroupLayout m_globalsLayout = nullptr, m_textureLayout = nullptr;
    WGPUPipelineLayout m_layout = nullptr;
    WGPUSampler m_sampler = nullptr;
    std::unordered_map<uint32_t, WGPURenderPipeline> m_pipelines;   // by target format
    std::unordered_map<WGPUTextureView, WGPUBindGroup> m_groups;    // a texture's, kept while it lives
    std::unordered_map<LibguiUi*, Atlas> m_atlases;
    std::unordered_map<uint64_t, WGPUTextureView> m_textures;
    uint64_t m_nextTexture = 1;
    std::vector<Slot> m_slots;
    uint32_t m_cursor = 0;
    uint32_t m_stride = 0;
    uint32_t m_lastDraws = 0;
    uint32_t m_atlasUploads = 0;
};

}  // namespace wgpuui
