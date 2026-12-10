#pragma once
// ── The runtime's side of a frame, for a renderer behind the contract ───────
// What the engine does each frame with an EngRendererProvider (DR-0039,
// WO-099): one renderer made over the world and the host, its surfaces, and
// a packet a frame (views, debug lines, the assets reloaded) handed to
// extract, then present. The primary camera becomes a view as the engine
// sees it: its place (CameraLook included), lens, clear and display transform.
//
// A libgui UI reaches the renderer as a draw list (prepareUi, uiDrawList),
// with the images it draws (createUiImage), when the renderer has CAP_UI.
//
// A skinned mesh's pose is the sim world's palette, which the host serves
// during extract only (RendererHost::setExtracting, around it here).
//
// Not yet the boot's: the runtime still draws through IRenderer, and GameUi
// through IRenderer's UI part. This is what
// the boot will call when it moves, with AssetService::setUploads(false) so
// the engine keeps its meshes on the CPU (WO-099's log).
#include <eng/eng_renderer.h>

#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

#include <flecs.h>

struct LibguiUi;
class LutLibrary;
class RendererHost;
namespace dbg { class DebugDraw; }

class PrimaryCameraFinder;

class RendererDriver {
public:
    RendererDriver() = default;
    ~RendererDriver();
    RendererDriver(const RendererDriver&) = delete;
    RendererDriver& operator=(const RendererDriver&) = delete;

    // False with why: the renderer refused (its reason), or one already made.
    // configJson: the renderer's own block (EngRendererCreateDesc::config_json); empty: none.
    bool create(const EngRendererProvider* provider, EngWorld* world, RendererHost& host, const std::string& configJson,
                std::string& why);
    void destroy();   // its surfaces with it
    bool live() const { return m_self != nullptr; }

    // 0 with why when the renderer refuses.
    // flags: ENG_SURFACE_F_HDR asks for an extended-range window; refused,
    // `result` says how (UNSUPPORTED: ask again without it).
    EngSurface createWindow(void* nativeWindow, void* nativeDisplay, uint32_t w, uint32_t h, std::string& why,
                            EngSurfaceFlags flags = 0, EngResult* result = nullptr);
    // The game's window (colour stage C): HDR when `wantHdr` and the renderer
    // makes one; else SDR. `hdr` says which, `note` why HDR was not made.
    EngSurface createGameWindow(void* nativeWindow, void* nativeDisplay, uint32_t w, uint32_t h, bool wantHdr,
                                bool& hdr, std::string& note, std::string& why);
    EngSurface createOffscreen(uint32_t w, uint32_t h, std::string& why);
    // An editor's scene or game view (CAP_EDITOR): drawn as an offscreen
    // surface is, and shown by a UI through surfaceImage.
    EngSurface createEditorViewport(uint32_t w, uint32_t h, std::string& why);
    EngResult resize(EngSurface s, uint32_t w, uint32_t h);
    void destroySurface(EngSurface s);   // and its surfaceImage
    // Another world for the renderer to read, between frames (contract 7):
    // the editor's Play and Stop. The renderer's reason on failure.
    EngResult setWorld(EngWorld* world, std::string& why);

    // The primary camera of `world` as a view of `surface` (the whole of it),
    // false when there is none. `luts` and `projectRoot` resolve its grading;
    // a LUT it grades with is found through `host` as grade_lut (kind OTHER,
    // the .cube's text), and read by the renderer. `finder` is the caller's,
    // kept across frames: it holds a cached query against `world`, so one made
    // per call rebuilt that query every frame.
    static bool primaryView(PrimaryCameraFinder& finder, flecs::world& world, EngSurface surface, LutLibrary& luts,
                            const std::filesystem::path& projectRoot, RendererHost* host, EngRenderView& out);

    struct Frame {
        uint64_t index = 0;
        double time = 0;
        float alpha = 1;
        const dbg::DebugDraw* debug = nullptr;   // its lines, with CAP_DEBUG_DRAW
        const EngUiDrawList* uis = nullptr;      // with CAP_UI; read during frame() only
        uint32_t uiCount = 0;
    };

    // A libgui UI, made ready to be handed on: libgui's triangle form, in
    // chunks a 16-bit index reaches. Once, before its first frame. False
    // without game UI in this build.
    static bool prepareUi(LibguiUi* ui);
    // Its last finished frame (after libgui_end_frame) as a draw list over
    // `surface`; `id` names the UI, the same each frame. Its pointers are
    // libgui's, valid until the UI's next libgui_begin_frame. Its clear colour
    // is opaque black, or with `ownBackground` libgui's clear colour, opaque
    // (a panel: a surface in the world, not a window onto what is behind it).
    // False without game UI in this build.
    static bool uiDrawList(LibguiUi* ui, EngSurface surface, uint32_t id, EngUiDrawList& out,
                           bool ownBackground = false);
    // An image every UI may draw (libgui's texture index for it): RGBA8,
    // sRGB-encoded, rows top first, copied. 0 for a size of 0 or past 16384.
    // Listed in every packet until destroyUiImage.
    uint64_t createUiImage(uint32_t width, uint32_t height, const void* rgba8);
    void destroyUiImage(uint64_t image);
    // A surface's picture as an image every UI may draw (contract 7): the
    // same id each call while the surface lives, listed in every packet;
    // 0 with no renderer, no CAP_UI, or a window surface. A UI over that
    // surface is drawn before the others, so it is in the picture; one
    // showing the surface it draws over is refused.
    uint64_t surfaceImage(EngSurface s);
    void forgetSurfaceImage(EngSurface s);
    // A UI to draw over `surface` in the next frame(), after Frame::uis (the
    // runtime's GameUi, each frame; a world panel's, into its own surface).
    // frame() takes the queue; so does dropQueuedUis() for a frame not drawn.
    // forgetUi before libgui_ui_free: it ends the UI at the renderer too, named
    // in the next packet's ended_uis (contract 8), until one is taken.
    void submitUi(LibguiUi* ui, EngSurface surface, bool ownBackground = false);
    void forgetUi(LibguiUi* ui);
    void dropQueuedUis() { m_queued.clear(); }
    // extract then present, the host's reloaded assets in the packet.
    // `presented`: a frame reached a window. The renderer's reason on failure.
    EngResult frame(const EngRenderView* views, uint32_t viewCount, const Frame& f, bool& presented, std::string& why);

    const EngRendererProvider* provider() const { return m_provider; }
    void* self() const { return m_self; }
    const void* part(const char* name, uint32_t version) const;

private:
    std::string lastError() const;

    const EngRendererProvider* m_provider = nullptr;
    void* m_self = nullptr;
    RendererHost* m_host = nullptr;
    std::vector<EngDebugLine> m_lines;
    struct UiImage { uint64_t id; uint32_t w, h; std::vector<uint8_t> rgba; };
    std::vector<UiImage> m_images;
    std::vector<EngUiTexture> m_imageList;
    std::vector<EngUiSurfaceImage> m_surfaceImages;   // listed in every packet with CAP_UI
    std::vector<EngSurface> m_windows;                // never shown as an image
    uint64_t m_nextImage = 1;
    struct Queued { LibguiUi* ui; EngSurface surface; bool ownBackground; };
    std::vector<Queued> m_queued;
    std::vector<std::pair<LibguiUi*, uint32_t>> m_uiIds;   // a UI's id, the same each frame
    // Ids of UIs forgotten since the last packet the renderer took: named in
    // the next one's ended_uis (contract 8), kept until one is taken.
    std::vector<uint32_t> m_ended;
    uint32_t m_nextUiId = 1;
    std::vector<EngUiDrawList> m_lists;
};
