#pragma once
// ── librhi_ui — the librhi renderer draws libgui's frames (WO-153) ──────────
//
// What wgpu_ui.h is to wgpu: a game's screen UI and its UI panels, from
// libgui's triangle form (libgui_enable_mesh), with libgui_ui.slang's code
// (render/ui/shaders/libgui_librhi.slang), the arithmetic bgfx and wgpu draw
// with. init() refuses a libgui the shader was not made for
// (render/ui/libgui_check.h).
//
// Nothing is bound. A frame's vertices go up whole into a buffer the vertex
// shader pulls from by index; a chunk is drawn with its first vertex as the
// base vertex (rhi_vertexIndex adds it), so libgui's chunk limit stands.
// Textures (atlas pages, images, panels) are bindless indices in root
// constants. Each Ui drawn in a frame has its own vertex and index buffers in
// upload memory, per frame set: a set is reused only once the GPU is past the
// frame that last wrote it. Atlas pages are rewritten by a copy in the
// frame's own list, before the pass that samples them.
//
// Built only with game UI (ENGINE_WITH_GAME_UI): elsewhere the renderer
// answers "no UI here" and nothing includes this.
#include <rhi/rhi.h>

#include <cstdint>
#include <string>
#include <unordered_map>
#include <vector>

struct LibguiUi;

namespace librhiui {

class UiPass {
public:
    // Checks the linked libgui, then makes the sampler. False with `error`
    // naming why; nothing is left made.
    bool init(RhiDevice* device, std::string& error);
    void shutdown();

    // Once per Ui, before its first frame: switches it to the mesh form and
    // gives it an empty atlas of its own. releaseUi before libgui_ui_free.
    void prepareUi(LibguiUi* ui);
    void releaseUi(LibguiUi* ui);
    bool knows(LibguiUi* ui) const { return m_atlases.count(ui) != 0; }

    // A texture libgui can show (images, panels shown in UI): the id to give
    // libgui. The texture stays the caller's; releaseTexture before it goes.
    uint64_t registerTexture(RhiTexture texture);
    void releaseTexture(uint64_t id);

    // What the target does with colour. Screen: a UNORM target shown as it
    // is, libgui's contract. Linear: an sRGB texture the scene samples (a
    // panel): linear colour, which the target encodes.
    enum class Output : uint8_t { Screen, Linear };

    // At the start of each frame, before any encode: the next frame set,
    // waited for, and the frame's first Ui takes its first buffers again.
    void beginFrame();
    // Records `ui`'s last finished frame into one render pass on `target`
    // (w x h pixels, `format`), left in COLOR_TARGET. `clear` (RGBA, as
    // stored) clears it first; null draws over what it holds. False,
    // recording nothing, for a Ui prepareUi has not seen. Batches naming an
    // unknown texture are skipped.
    bool encode(RhiCommandList* cl, LibguiUi* ui, RhiTexture target, RhiFormat format, uint32_t w, uint32_t h,
                const float* clear, Output output);
    // After the frame's list is submitted: `done` is when the GPU is past it.
    void submitted(RhiTimelineValue done);

    // Draws made by the last encode, and atlas pages uploaded since init:
    // a test's counters.
    uint32_t lastDraws() const { return m_lastDraws; }
    uint32_t atlasUploads() const { return m_atlasUploads; }

private:
    static constexpr uint32_t kSets = 3;   // as the forward pass's frames in flight
    struct AtlasPage {
        RhiTexture texture{};
        uint32_t size = 0;
        uint64_t version = UINT64_MAX;
    };
    using Atlas = std::vector<AtlasPage>;
    struct Buffer { RhiBuffer buffer{}; uint64_t capacity = 0; void* mapped = nullptr; };
    struct Slot { Buffer vertices, indices; };
    struct Set {
        std::vector<Slot> slots;
        std::vector<RhiBuffer> staging;   // atlas uploads recorded this frame, released once submitted
        RhiTimelineValue done = 0;
    };

    void destroyAtlas(Atlas& atlas);
    void uploadAtlas(RhiCommandList* cl, LibguiUi* ui, Atlas& atlas);
    RhiPipeline pipelineFor(RhiFormat format);
    bool write(Buffer& b, const void* data, uint64_t bytes, uint32_t usage, const char* label);
    void releaseBuffer(Buffer& b);

    RhiDevice* m_device = nullptr;
    RhiSampler m_sampler{};
    std::unordered_map<uint32_t, RhiPipeline> m_pipelines;   // by target format
    std::unordered_map<LibguiUi*, Atlas> m_atlases;
    std::unordered_map<uint64_t, RhiTexture> m_textures;
    uint64_t m_nextTexture = 1;
    Set m_sets[kSets];
    uint32_t m_set = 0;
    uint32_t m_cursor = 0;
    uint32_t m_stride = 0;
    uint32_t m_lastDraws = 0;
    uint32_t m_atlasUploads = 0;
};

}  // namespace librhiui
