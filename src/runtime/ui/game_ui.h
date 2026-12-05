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
#include <string>
#include <vector>

#include <chrono>

struct LibguiUi;
struct IRenderer;
class IPlatform;
namespace uiin { struct Event; }

// What a gamepad sends to a menu. Next and Previous move focus, Accept presses
// what has it, Back is Escape (close a popup, leave a field; the game reads it
// too, to close its menu).
enum class UiNav : uint8_t { Next, Previous, Accept, Back };

class GameUi {
public:
    // font: a TrueType/OpenType file's bytes, copied by libgui. renderer and
    // platform may be null (a test): nothing is drawn, no event is taken.
    GameUi(IRenderer* renderer, IPlatform* platform, const void* font, size_t fontSize);
    ~GameUi();
    GameUi(const GameUi&) = delete;
    GameUi& operator=(const GameUi&) = delete;

    // False when libgui refused the font; error() says why.
    bool ok() const { return m_ui != nullptr; }
    const std::string& error() const { return m_error; }

    // Begin a frame of width x height logical units at `scale` pixels per
    // unit. Input queued since the last frame goes in first. Null when a frame
    // is already open or the UI could not be made.
    LibguiUi* beginFrame(float width, float height, float scale);
    // Finish the open frame and hand it to the renderer. False with none open.
    bool endFrame();
    bool inFrame() const { return m_inFrame; }

    // The runtime calls this after each frame is presented. A frame begun and
    // not ended is ended here (and said so, once); with no frame this frame,
    // the window's UI events are dropped, since nothing showed to take them.
    void frameDone();

    // Input, applied at the next beginFrame. pushEvents empties `events`.
    void pushEvents(std::vector<uiin::Event>& events);
    void pushNav(UiNav nav, bool pressed);

    // From the last finished frame: the pointer or the keyboard is over or in
    // the UI, so the game should not take that click or key for itself.
    bool wantsPointer() const { return m_wantsPointer; }
    bool wantsKeyboard() const { return m_wantsKeyboard; }
    // The renderer draws this UI (prepareUi said yes).
    bool drawn() const { return m_drawn; }
    uint64_t framesBuilt() const { return m_frames; }

    LibguiUi* ui() const { return m_ui; }

private:
    IRenderer*  m_renderer = nullptr;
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
    std::chrono::steady_clock::time_point m_last{};
    std::vector<uiin::Event> m_scratch;
};
