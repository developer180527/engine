#pragma once
// ── GameUi — a game's UI on libgui (WO-067, docs/contracts/game-ui.md) ──────
//
// One libgui Ui for the screen. The game builds a frame between beginFrame and
// endFrame with libgui's own C API (libgui.h), and the renderer draws it over
// the backbuffer. This class does what libgui leaves to its host:
//
//   input   the window's UI events (runtime/platform/ui_input.h) go in before
//           each frame; pushNav takes a gamepad's moves, or anything else that
//           has no keyboard, as the keys libgui's keymap already binds
//   clock   each frame's dt, from the last frame begun
//   output  the finished frame to the renderer, the cursor shape to the window
//   panels  Uis the scene shows on a surface (a cockpit screen, a terminal):
//           each draws into a texture, and the window's pointer reaches it
//           through the camera's ray, by a picker the runtime sets
//   idle    the last frame built is shown until the next one: a game builds
//           only when needsFrame() says libgui must (input waits, an animation
//           is due, the size changed) or its own numbers changed, so a still
//           HUD does no UI work at all (WO-067 step 4)
//
// Keyboard focus follows the PC convention on every OS: Tab visits every
// control, Space and Enter press the focused one. macOS's convention visits
// only text fields and lists, which leaves a pause menu out of reach of the
// keyboard and of a gamepad (WO-067's note on it).
//
// Main thread only. Created by EngineRuntime::gameUi() on first use; a game
// that never asks for UI never makes one.
#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

#include <chrono>

struct LibguiUi;
struct IRenderer;
class RendererDriver;
class MaterialRegistry;
class IPlatform;
namespace uiin { struct Event; }

// What a gamepad sends to a menu. Next and Previous move focus, Accept presses
// what has it, Back is Escape (close a popup, leave a field; the game reads it
// too, to close its menu).
enum class UiNav : uint8_t { Next, Previous, Accept, Back };

class GameUi {
public:
    // font: a TrueType/OpenType file's bytes, copied by libgui. renderer and
    // platform may be null: nothing is drawn (until useDriver, behind the
    // contract, where renderer is always null), no event is taken.
    GameUi(IRenderer* renderer, IPlatform* platform, const void* font, size_t fontSize);
    ~GameUi();
    GameUi(const GameUi&) = delete;
    GameUi& operator=(const GameUi&) = delete;

    // False when libgui refused the font; error() says why.
    bool ok() const { return m_ui != nullptr; }
    // It holds an IRenderer: never behind the contract (for tests).
    bool holdsIRenderer() const { return m_renderer != nullptr; }
    const std::string& error() const { return m_error; }

    // Begin a frame of width x height logical units at `scale` pixels per
    // unit. Input queued since the last frame goes in first. Null when a frame
    // is already open or the UI could not be made.
    LibguiUi* beginFrame(float width, float height, float scale);
    // Finish the open frame and hand it to the renderer. False with none open.
    bool endFrame();
    bool inFrame() const { return m_inFrame; }

    // True when a frame must be built at this size for the UI to be right:
    // none built yet, the size or scale changed, input is waiting for it, or
    // libgui asked to be woken (an animation, a caret's blink). False also
    // while a frame is open. A game builds when this or its own state says so.
    bool needsFrame(float width, float height, float scale);

    // The runtime calls this at the end of each engine frame. A frame begun
    // and not ended is ended here (and said so, once). With none built this
    // frame, the last one is shown again: libgui keeps its mesh until the
    // next begin, so nothing is rebuilt. The window's UI events wait for the
    // next frame.
    void frameDone();

    // Input, applied at the next beginFrame. pushEvents empties `events`.
    void pushEvents(std::vector<uiin::Event>& events);
    // The window's events as the platform delivers them (it does this itself
    // with a platform; a test calls it): pointer events go to the panel under
    // the camera's ray, the rest wait for the screen's next frame. Empties it.
    void routeWindowEvents(std::vector<uiin::Event>& events);
    void pushNav(UiNav nav, bool pressed);

    // From the last finished frame: the pointer or the keyboard is over or in
    // the UI, so the game should not take that click or key for itself. Over
    // a panel, or dragging on one, the pointer is the UI's too.
    bool wantsPointer() const { return m_wantsPointer || m_hoverPanel || m_capturePanel; }
    bool wantsKeyboard() const { return m_wantsKeyboard; }
    // The renderer draws this UI (prepareUi said yes).
    bool drawn() const { return m_drawn; }
    // A renderer behind the contract draws it instead (WO-099): its frames
    // and images go to `driver`, over `surface`. A world panel is drawn into
    // an offscreen surface of its own, which its material (made in
    // `materials`) names as "engine://surface/<id>": with a renderer that has
    // CAP_SURFACE_TEXTURE, else refused. Panels made before stay undrawn.
    void useDriver(RendererDriver* driver, uint32_t surface, MaterialRegistry* materials);
    uint64_t framesBuilt() const { return m_frames; }
    // Engine frames the UI was on screen in: each frame built, and each one
    // after it that showed it again (with a renderer, each was submitted).
    uint64_t framesShown() const { return m_shown; }
    // Bumped by anything that changes what the UI shows: a frame built (the
    // screen's or a panel's), an image made or freed. The runtime draws a
    // frame when it moved (its still-frame check).
    uint64_t revision() const { return m_revision; }
    // Seconds until the screen's UI asks for its next frame by itself (an
    // animation, a caret's blink, a notification due): libgui's repaint_after
    // from the last frame built, less the time since. Infinity: only input
    // wakes it.
    double wakeInSeconds() const;

    LibguiUi* ui() const { return m_ui; }

    // ── Panels (WO-067 step 3b) ──────────────────────────────────────────────
    // Where a panel is in the scene, opaque here: the picker reads it.
    struct PanelPlace { void* world = nullptr; uint64_t entity = 0; };
    // The camera's ray through window point (x, y), in the window's logical
    // units, against one panel's surface: true with t (to compare panels) and
    // the UV on it, 0..1 from the panel's top-left. bounded = false: anywhere
    // on the surface's plane, for a drag held past the edge.
    using Picker = std::function<bool(float x, float y, const PanelPlace& place, bool bounded,
                                      float& t, float& u, float& v)>;
    void setPicker(Picker picker) { m_picker = std::move(picker); }

    // A panel width x height logical units, drawn at `scale` pixels per unit.
    // Its id (never reused) and the renderer's material for it (0: built, not
    // drawn: no renderer, or it draws no panel). 0 with `error` set when it
    // cannot be made.
    // The most panels at once, whichever renderer draws them (eng_ui.h).
    static constexpr size_t kMaxPanels = 4;
    // The most images at once, likewise: it was IRenderer's, and behind the
    // contract every one went into each frame's packet with no end (BUG-0299).
    static constexpr size_t kMaxImages = 64;
    size_t panelCount() const { return m_panels.size(); }
    // Zero with `error` said: refused, as a fifth is ("at most 4").
    uint32_t createPanel(float width, float height, float scale, PanelPlace place,
                         uint32_t& material, std::string& error);
    bool destroyPanel(uint32_t id);
    bool hasPanel(uint32_t id) const { return findPanel(id) != nullptr; }
    // As for the screen: a frame is built between begin and end; the panel's
    // texture keeps the last one until the next. needsFrame: none built yet,
    // input waiting for it, or libgui asked to be woken.
    LibguiUi* beginPanelFrame(uint32_t id);
    bool endPanelFrame(uint32_t id);
    bool panelNeedsFrame(uint32_t id);
    float panelWidth(uint32_t id) const;
    float panelHeight(uint32_t id) const;
    float panelScale(uint32_t id) const;
    uint64_t panelFramesBuilt(uint32_t id) const;
    bool panelInFrameOf(uint32_t id) const { const Panel* p = findPanel(id); return p && p->inFrame; }
    // The renderer draws this panel into a texture (it has a material).
    bool panelDrawn(uint32_t id) const { const Panel* p = findPanel(id); return p && p->material; }
    // Behind the contract: the offscreen surface it is drawn into; 0 for none.
    uint32_t panelSurface(uint32_t id) const { const Panel* p = findPanel(id); return p ? p->surface : 0; }
    // The panel under the pointer, or holding it in a drag; 0 for none.
    uint32_t pointerPanel() const { return m_capturePanel ? m_capturePanel : m_hoverPanel; }

    // ── Images ───────────────────────────────────────────────────────────────
    // A picture the screen and every panel can draw: width x height RGBA8,
    // sRGB-encoded, straight alpha, rows top first, copied. Its libgui texture
    // index, or 0 with `error` set (no renderer draws UI, or it refused).
    // Freed by destroyImage, or with this UI.
    uint64_t createImage(uint32_t width, uint32_t height, const void* rgba, std::string& error);
    bool destroyImage(uint64_t image);
    bool hasImage(uint64_t image) const;

private:
    void submit();   // this frame's UI to whichever renderer draws it
    uint32_t driverPanel(LibguiUi* ui, uint32_t width, uint32_t height, uint32_t& material);
    IRenderer*  m_renderer = nullptr;
    RendererDriver* m_driver = nullptr;   // set: the renderer is behind the contract
    uint32_t    m_surface = 0;
    MaterialRegistry* m_materials = nullptr;   // behind the contract: panels' materials
    IPlatform*  m_platform = nullptr;
    LibguiUi*   m_ui = nullptr;
    std::string m_error;
    bool        m_inFrame = false;
    bool        m_begunThisFrame = false;
    bool        m_drawn = false;
    bool        m_wantsPointer = false, m_wantsKeyboard = false;
    bool        m_leftOpenSaid = false;
    uint8_t     m_mods = 0;        // the keyboard's modifiers (shift 1, ctrl 2, alt 4, super 8), restored after a nav move
    uint32_t    m_cursor = 0;      // libgui's cursor number last set on the window
    uint64_t    m_frames = 0;
    uint64_t    m_shown = 0;
    uint64_t    m_revision = 0;
    float       m_repaintAfter = -1.0f;   // the last frame's; < 0: until an event
    float       m_lastW = 0, m_lastH = 0, m_lastScale = 0;   // the last frame built
    bool        m_droppedSaid = false;
    std::chrono::steady_clock::time_point m_last{};
    std::vector<uiin::Event> m_scratch;
    std::vector<uiin::Event> m_pending;   // the window's events since the last frame built

    struct Panel {
        uint32_t   id = 0;
        LibguiUi*  ui = nullptr;
        float      width = 0, height = 0, scale = 1;
        PanelPlace place;
        uint32_t   material = 0;
        uint32_t   surface = 0;   // behind the contract: what it is drawn into
        bool       inFrame = false;
        uint64_t   frames = 0;
        size_t     queued = 0;   // events pushed since the last frame built
        std::chrono::steady_clock::time_point last{};
    };
    std::vector<Panel> m_panels;
    std::vector<uint64_t> m_images;   // libgui texture indices this UI made
    uint32_t    m_nextPanel = 1;
    uint32_t    m_hoverPanel = 0, m_capturePanel = 0;
    uint32_t    m_panelButtons = 0;   // buttons held on m_capturePanel, a bit each
    Picker      m_picker;

    void collectInput();
    Panel* findPanel(uint32_t id);
    const Panel* findPanel(uint32_t id) const;
    // Where a window point lands: the nearest panel hit, 0 for none.
    uint32_t pickPanel(float x, float y, float& px, float& py);
    bool pickOn(const Panel& p, float x, float y, bool bounded, float& px, float& py);
    void toPanel(Panel& p, const uiin::Event& e, float px, float py);
    void leavePanel(uint32_t id);
    // Sends a pointer event to the panel it is for. True: the screen's UI
    // takes it too (moves always, so its hover stays right).
    bool routePointer(const uiin::Event& e);
};
