#pragma once
// libgui_bgfx — bgfx draws libgui's frames: a game's UI through the renderer
// (WO-067), and the editor's once it moves to libgui (WO-105). It uses
// libgui's triangle form (libgui_enable_mesh): bgfx carries at most five
// vec4s of instance data and a libgui instance needs six, so the instanced
// path is out, and the mesh is libgui's documented fallback for exactly this
// case.
//
// The shaders (shaders/libgui_ui.slang, which wgpu's draws too, at bgfx's
// bindings in {vs,fs}_libgui.slang) are a port of libgui's ui.wgsl at one contract
// version; init() refuses a library they were not ported for
// (libgui_check.h, which the wgpu renderer's port checks too).
#include <bgfx/bgfx.h>
#include <libgui.h>
#include "render/ui/libgui_check.h"

#include <cstdint>
#include <string>
#include <unordered_map>
#include <vector>

class LibguiBgfx {
public:
    bool init(std::string& error);
    void shutdown();

    // A texture libgui can show (libgui_viewport, painter images). The id
    // returned is what to pass to libgui as the texture.
    uint64_t registerTexture(bgfx::TextureHandle tex);
    // Point an existing id at a new handle (a resized render target).
    void setTexture(uint64_t id, bgfx::TextureHandle tex) { m_textures[id] = tex; }
    // Forget an id: what draws it after this draws nothing. The texture is the caller's.
    void releaseTexture(uint64_t id) { m_textures.erase(id); }

    // Call once per Ui, after libgui_ui_new and before its first render():
    // switches it to the mesh form, caps a mesh chunk at what one 16-bit
    // transient upload can hold, and gives it its own atlas textures (any left
    // at this address by a Ui freed without releaseUi are dropped).
    void prepareUi(LibguiUi* ui);
    // Call before libgui_ui_free: destroys that Ui's atlas textures.
    void releaseUi(LibguiUi* ui);

    // What the target does with colour. Screen: a UNORM target shown as it
    // is, libgui's contract. SrgbTexture: an sRGB texture the scene samples
    // (a world panel): the shader writes linear colour, the GPU encodes it.
    enum class Output : uint8_t { Screen, SrgbTexture };
    // Draw libgui's last finished frame into `view`, whose target is
    // fbWidth x fbHeight pixels. Call after libgui_end_frame. False, drawing
    // nothing, for a Ui prepareUi has not seen.
    bool render(LibguiUi* ui, bgfx::ViewId view, uint16_t fbWidth, uint16_t fbHeight, Output output);

    // A finished frame as plain data, its pointers valid while it is drawn:
    // what a renderer behind the contract is handed (EngUiDrawList, contract 3),
    // or a Ui's own (frameOf). Chunks hold at most 65536 vertices.
    struct Frame {
        float width = 0, height = 0, scale = 1;
        const uint8_t* vertices = nullptr;   // libgui's vertex, this layout's stride
        const uint32_t* indices = nullptr;
        const LibguiBatch* batches = nullptr;
        const LibguiMeshChunk* chunks = nullptr;
        const LibguiAtlasPage* pages = nullptr;
        uint64_t vertexCount = 0, indexCount = 0, batchCount = 0, chunkCount = 0, pageCount = 0;
    };
    static Frame frameOf(LibguiUi* ui);
    uint32_t vertexStride() const { return m_layout.getStride(); }
    // The same, for a frame whose atlas is kept under `key` (made on first
    // use, freed by releaseKey).
    void render(const void* key, const Frame& frame, bgfx::ViewId view, uint16_t fbWidth, uint16_t fbHeight,
                Output output);
    void releaseKey(const void* key);

    // render() in two halves, for a caller whose frame is gone before it
    // draws (a renderer behind the contract reads the packet during extract
    // only): prepare uploads the atlas and copies the mesh into this bgfx
    // frame's transient buffers; submit draws them, before bgfx::frame.
    struct Prepared {
        // `image`: the registered texture id it drew from (0: an atlas page),
        // for a caller that binds it again at submit (a surface's picture,
        // remade by a resize between prepare and submit).
        struct Draw { uint32_t chunk, first, count; bgfx::TextureHandle tex; uint64_t image; };
        std::vector<bgfx::TransientVertexBuffer> vertices;
        std::vector<bgfx::TransientIndexBuffer> indices;
        std::vector<Draw> draws;
        float width = 0, height = 0, scale = 1;
    };
    void prepare(const void* key, const Frame& frame, Prepared& out);
    void submit(const Prepared& p, bgfx::ViewId view, uint16_t fbWidth, uint16_t fbHeight, Output output);

    // The texture holding a Ui's atlas page, or invalid: for tests.
    bgfx::TextureHandle atlasPage(const void* ui, size_t page) const {
        const auto it = m_atlases.find(ui);
        return it == m_atlases.end() || page >= it->second.size() ? bgfx::TextureHandle BGFX_INVALID_HANDLE
                                                                  : it->second[page].tex;
    }
    // The atlases kept (one a Ui or key) and every page uploaded so far: for
    // tests, which hold a UI's atlas to one upload until the UI ends.
    size_t atlasCount() const { return m_atlases.size(); }
    uint64_t atlasPageUploads() const { return m_pageUploads; }

private:
    // Atlas textures are per Ui. A page's version counts the glyphs added to
    // that atlas, so two Uis with their own fonts reach the same version with
    // different pixels ("Scene" and "Asset" are both version 5); a cache
    // shared by version would draw one window's text with the other's glyphs.
    // Uis made with libgui_ui_new_sharing_fonts upload the same page each.
    struct AtlasPage {
        bgfx::TextureHandle tex = BGFX_INVALID_HANDLE;
        uint32_t size = 0;
        uint64_t version = UINT64_MAX;
    };
    using Atlas = std::vector<AtlasPage>;
    static void destroyAtlas(Atlas& atlas);
    void uploadAtlas(const Frame& frame, Atlas& atlas);

    bgfx::VertexLayout   m_layout;
    bgfx::ProgramHandle  m_program  = BGFX_INVALID_HANDLE;
    bgfx::UniformHandle  m_uGlobals = BGFX_INVALID_HANDLE;
    bgfx::UniformHandle  m_sTex     = BGFX_INVALID_HANDLE;
    std::unordered_map<const void*, Atlas> m_atlases;   // a LibguiUi*, or a renderer's key
    uint64_t             m_nextTexture = 1;
    uint64_t             m_pageUploads = 0;
    std::unordered_map<uint64_t, bgfx::TextureHandle> m_textures;
};
