#pragma once
// libgui_bgfx — bgfx draws libgui's frames: a game's UI through the renderer
// (WO-067), and the editor's once it moves to libgui (WO-105). It uses
// libgui's triangle form (libgui_enable_mesh): bgfx carries at most five
// vec4s of instance data and a libgui instance needs six, so the instanced
// path is out, and the mesh is libgui's documented fallback for exactly this
// case.
//
// The shaders (shaders/*.sc) are a port of libgui's ui.wgsl at one contract
// version, kShaderContract. init() refuses a library whose
// libgui_contract_version() differs, or whose vertex layout is not the one the
// shaders read: a pre-1.0 change stops there, by name, instead of drawing a
// nearly-right frame.
#include <bgfx/bgfx.h>
#include <libgui.h>

#include <cstdint>
#include <string>
#include <unordered_map>
#include <vector>

class LibguiBgfx {
public:
    // The libgui render contract the shaders were ported from.
    static constexpr uint32_t kShaderContract = 5;

    // The checks init() makes before touching bgfx: ABI, contract version and
    // vertex layout, against the linked library. Static, so a test can run
    // them without a GPU. False with `error` naming what disagrees.
    static bool checkLibrary(std::string& error);
    // Contract version alone, for a given number (the test feeds a wrong one).
    static bool checkContract(uint32_t libraryContract, std::string& error);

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

    // The band of an n x n R8 page whose rows changed since `rowHash` was
    // taken, [first, last]; false when none did. `rowHash` (n entries) is
    // brought up to date. An atlas page goes up as this band only.
    static bool changedRows(const uint8_t* page, uint32_t n, std::vector<uint64_t>& rowHash, uint32_t& first,
                            uint32_t& last);

private:
    // Atlas textures are per Ui. A page's version counts the glyphs added to
    // that atlas, so two Uis with their own fonts reach the same version with
    // different pixels ("Scene" and "Asset" are both version 5); a cache
    // shared by version would draw one window's text with the other's glyphs.
    // Uis made with libgui_ui_new_sharing_fonts upload the same page each.
    // A page is uploaded as the band of rows that changed, found by a hash
    // per row (16 KB a page, where a copy of the pixels would be 4 MB).
    struct AtlasPage {
        bgfx::TextureHandle tex = BGFX_INVALID_HANDLE;
        uint32_t size = 0;
        uint64_t version = UINT64_MAX;
        std::vector<uint64_t> rowHash;   // of what the texture holds
    };
    using Atlas = std::vector<AtlasPage>;
    static void destroyAtlas(Atlas& atlas);
    static void uploadAtlas(LibguiUi* ui, Atlas& atlas);

    bgfx::VertexLayout   m_layout;
    bgfx::ProgramHandle  m_program  = BGFX_INVALID_HANDLE;
    bgfx::UniformHandle  m_uGlobals = BGFX_INVALID_HANDLE;
    bgfx::UniformHandle  m_sTex     = BGFX_INVALID_HANDLE;
    std::unordered_map<LibguiUi*, Atlas> m_atlases;
    uint64_t             m_nextTexture = 1;
    std::unordered_map<uint64_t, bgfx::TextureHandle> m_textures;
};
