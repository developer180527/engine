#include "runtime/platform/hdr_surface.h"
#include "runtime/platform/sdl3_platform.h"
#include "runtime/platform/title_bar.h"
#include "runtime/input/sdl3_keymap.h"
#include "core/memory/mem.h"

#include <SDL3/SDL.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <cstdio>

bool Sdl3Platform::init(const PlatformConfig& cfg) {
    // Video only. Gamepads are initialized by the hid backend when it lands,
    // so a headless/dedicated build never spins up input subsystems it has no
    // use for. SDL_Init is refcounted, so both can coexist.
    if (!ensureVideo()) return false;

    // No SDL_WINDOW_OPENGL/VULKAN/METAL flag: bgfx creates its own device from
    // the native handle, and asking SDL for a graphics-API window here would
    // make it build a context bgfx then ignores.
    SDL_WindowFlags flags = SDL_WINDOW_RESIZABLE
                          | SDL_WINDOW_HIGH_PIXEL_DENSITY;
    // The C API's ENG_WINDOW_HIDDEN: shown once its first frame is ready.
    if (cfg.startHidden) flags |= SDL_WINDOW_HIDDEN;
    m_window = SDL_CreateWindow(cfg.title.c_str(), cfg.width, cfg.height, flags);
    if (!m_window) {
        std::printf("[Platform] SDL_CreateWindow failed: %s\n", SDL_GetError());
        return false;
    }
    // Same seam as the GLFW backend, and for the same reason: the window stays
    // decorated (no SDL_WINDOW_BORDERLESS), only the bar's drawing is
    // suppressed. See runtime/platform/title_bar.h.
    if (cfg.hideTitleBar && !platwin::hideTitleBar(nativeWindowHandle()))
        std::printf("[Platform] title bar hiding not implemented on this "
                    "platform - using the system title bar\n");
    m_shouldClose = false;
    return true;
}

void Sdl3Platform::shutdown() {
    setLiveResizeHook({});
    for (SDL_Cursor*& c : m_cursors)
        if (c) { SDL_DestroyCursor(c); c = nullptr; }
    if (m_window) { SDL_DestroyWindow(m_window); m_window = nullptr; }
    // The video subsystem only: SDL_Init is refcounted per subsystem, and the
    // hid backend may hold the gamepad one.
    if (m_ownsSdl) { SDL_QuitSubSystem(SDL_INIT_VIDEO); m_ownsSdl = false; }
}

// ── SDL's own allocations, in the tagged heaps (WO-102) ─────────────────────
// SDL_SetMemoryFunctions makes every SDL_malloc land in mem::Tag::Platform, so
// the census and a project's per-tag budget see the window backend too. It is
// installed before SDL's first allocation that THIS process makes through the
// platform, and it stays safe if something allocated through SDL earlier (the
// hid backend, a tool): mem::free and mem::realloc hand a pointer they do not
// own to std::free and std::realloc, which is what SDL used before.
namespace {
// malloc's alignment, which SDL may assume: 16 on every 64-bit target, where
// alignof(max_align_t) can be 8 (macOS arm64).
constexpr size_t kSdlAlign = alignof(std::max_align_t) > 16 ? alignof(std::max_align_t) : 16;
void* SDLCALL sdlMalloc(size_t n) {
    return mem::alloc(n ? n : 1, kSdlAlign, mem::Tag::Platform);
}
void* SDLCALL sdlCalloc(size_t count, size_t size) {
    if (size && count > SIZE_MAX / size) return nullptr;
    const size_t n = count * size ? count * size : 1;
    void* p = mem::alloc(n, kSdlAlign, mem::Tag::Platform);
    if (p) std::memset(p, 0, n);
    return p;
}
void* SDLCALL sdlRealloc(void* p, size_t n) {
    if (!p) return sdlMalloc(n);
    return mem::realloc(p, n ? n : 1, kSdlAlign);   // keeps the block's tag
}
void SDLCALL sdlFree(void* p) { mem::free(p); }

void routeSdlMemory() {
    static bool routed = false;
    if (routed) return;
    routed = true;
    if (!SDL_SetMemoryFunctions(sdlMalloc, sdlCalloc, sdlRealloc, sdlFree))
        std::printf("[Platform] SDL's allocations stay on the system heap: %s\n", SDL_GetError());
}
}  // namespace

bool Sdl3Platform::ensureVideo() const {
    routeSdlMemory();
    if (SDL_WasInit(SDL_INIT_VIDEO)) return true;
    if (!SDL_InitSubSystem(SDL_INIT_VIDEO)) {
        std::printf("[Platform] SDL video init failed: %s\n", SDL_GetError());
        return false;
    }
    m_ownsSdl = true;
    return true;
}

void* Sdl3Platform::nativeWindowHandle() const {
    if (!m_window) return nullptr;
    const SDL_PropertiesID props = SDL_GetWindowProperties(m_window);
#if defined(SDL_PLATFORM_MACOS)
    return SDL_GetPointerProperty(props, SDL_PROP_WINDOW_COCOA_WINDOW_POINTER, nullptr);
#elif defined(SDL_PLATFORM_WIN32)
    return SDL_GetPointerProperty(props, SDL_PROP_WINDOW_WIN32_HWND_POINTER, nullptr);
#elif defined(SDL_PLATFORM_LINUX)
    // Wayland reports a surface pointer; X11 reports a window ID as a number.
    if (void* surf = SDL_GetPointerProperty(
            props, SDL_PROP_WINDOW_WAYLAND_SURFACE_POINTER, nullptr))
        return surf;
    return (void*)(uintptr_t)SDL_GetNumberProperty(
        props, SDL_PROP_WINDOW_X11_WINDOW_NUMBER, 0);
#else
#  error "port: the SDL3 main window needs native window handle retrieval"
#endif
}

void* Sdl3Platform::nativeDisplayHandle() const {
    if (!m_window) return nullptr;
#if defined(SDL_PLATFORM_LINUX)
    const SDL_PropertiesID props = SDL_GetWindowProperties(m_window);
    if (void* wl = SDL_GetPointerProperty(
            props, SDL_PROP_WINDOW_WAYLAND_DISPLAY_POINTER, nullptr))
        return wl;
    return SDL_GetPointerProperty(props, SDL_PROP_WINDOW_X11_DISPLAY_POINTER, nullptr);
#else  // any OS: only X11/Wayland pass a display connection alongside the window
    return nullptr;
#endif
}

void* Sdl3Platform::backendWindowHandle() const { return m_window; }

void Sdl3Platform::setNativeEventHook(NativeEventHook hook) {
    m_eventHook = std::move(hook);
}

// Live resize: on macOS a window-edge drag runs the OS's modal loop inside
// SDL_PumpEvents, so pollEvents does not return until the mouse is released.
// SDL still delivers SDL_EVENT_WINDOW_EXPOSED (data1 = 1) to event WATCHERS
// during that loop, on the main thread, and expects a redraw from there. A
// queued event would only arrive after the drag, which is the stretching.
void Sdl3Platform::setLiveResizeHook(LiveResizeHook hook) {
    const bool had = static_cast<bool>(m_liveResizeHook);
    m_liveResizeHook = std::move(hook);
    if (m_liveResizeHook && !had)      SDL_AddEventWatch(&Sdl3Platform::liveResizeWatch, this);
    else if (!m_liveResizeHook && had) SDL_RemoveEventWatch(&Sdl3Platform::liveResizeWatch, this);
}

bool Sdl3Platform::liveResizeWatch(void* self, SDL_Event* e) {
    auto* p = static_cast<Sdl3Platform*>(self);
    if (e->type == SDL_EVENT_WINDOW_EXPOSED && e->window.data1 == 1 &&
        p->m_liveResizeHook && !p->m_inLiveResizeHook) {
        p->m_inLiveResizeHook = true;   // the frame it draws must not re-enter
        p->m_liveResizeHook();
        p->m_inLiveResizeHook = false;
    }
    return true;   // a watcher's return value is ignored
}

void Sdl3Platform::pollEvents() {
    // SDL has ONE process-wide event queue, unlike GLFW's per-window
    // callbacks: whoever pumps it sees every window's events. Drain it fully
    // here and fan every event out to the hook, since ImGui and the window
    // input source both need to see them but only one component can own the
    // pump.
    SDL_Event e;
    while (SDL_PollEvent(&e)) {
        // What a window may have to redraw for (waitEvents).
        m_sawWindowEvent = m_sawWindowEvent ||
            (e.type >= SDL_EVENT_WINDOW_FIRST && e.type <= SDL_EVENT_WINDOW_LAST &&
             e.type != SDL_EVENT_WINDOW_HDR_STATE_CHANGED) ||
            (e.type >= SDL_EVENT_KEY_DOWN && e.type < SDL_EVENT_CLIPBOARD_UPDATE) ||
            (e.type >= SDL_EVENT_DROP_FILE && e.type <= SDL_EVENT_DROP_POSITION) ||
            e.type == SDL_EVENT_QUIT;
        // Observers first (ImGui, the window input source) — they must see
        // every event, including the close request we act on below.
        if (m_eventHook) m_eventHook(&e);
        translateUiEvent(e);   // no-op unless UI input is on or a tool window exists
        switch (e.type) {
            // Both are the user asking to close: the window's close button,
            // and the app-wide quit (Cmd+Q, the Dock, a logout). A game that
            // handles close decides (kWindowHandleClose).
            case SDL_EVENT_QUIT:
                onCloseRequested();
                break;
            case SDL_EVENT_WINDOW_CLOSE_REQUESTED:
                if (m_window &&
                    e.window.windowID == SDL_GetWindowID(m_window))
                    onCloseRequested();
                break;
            default: break;
        }
    }
    gatherWindowEvents();
}

void Sdl3Platform::onCloseRequested() {
    WindowEvent ev; ev.type = WindowEvent::Type::CloseRequested;
    m_windowEvents.push_back(ev);
    if (!m_handleClose) m_shouldClose = true;
}

bool Sdl3Platform::shouldClose() const { return m_shouldClose; }
void Sdl3Platform::requestClose()      { m_shouldClose = true; }

void Sdl3Platform::framebufferSize(int& w, int& h) const {
    if (!m_window) { w = 0; h = 0; return; }
    // In PIXELS, not logical points — the distinction matters on retina and
    // on fractional-scaling Wayland, and bgfx wants pixels.
    SDL_GetWindowSizeInPixels(m_window, &w, &h);
}

bool Sdl3Platform::waitEvents(double timeoutSeconds) {
    // Rounded up: a wait that ends early wakes the caller to do nothing. NaN
    // does not wait; negative, infinite, or longer than SDL can count (about
    // 24 days of milliseconds) waits for an event. Converting those to Sint32
    // was undefined (UBSan, engWaitEvents(e, INFINITY); BUG-0114).
    const double msWanted = std::ceil(timeoutSeconds * 1000.0);
    const Sint32 ms = std::isnan(timeoutSeconds) ? 0
                    : (timeoutSeconds < 0.0 || !(msWanted < (double)INT32_MAX)) ? -1
                    : (Sint32)msWanted;
    // Wait WITHOUT taking the event (a null event leaves it queued), then
    // drain through the normal path so close handling and the window-state
    // diff live in exactly one place. Popping it and pushing it back, as this
    // used to, moved it behind anything queued meanwhile.
    SDL_WaitEventTimeout(nullptr, ms);
    m_sawWindowEvent = false;
    pollEvents();
    return m_sawWindowEvent;
}

void Sdl3Platform::setTitle(const std::string& title) {
    if (m_window) SDL_SetWindowTitle(m_window, title.c_str());
}

void Sdl3Platform::setCursorMode(CursorMode mode) {
    if (!m_window) return;
    // Relative mode hides the cursor, confines it, and switches SDL to raw
    // relative deltas — the same bundle GLFW's CURSOR_DISABLED gives.
    SDL_SetWindowRelativeMouseMode(m_window, mode == CursorMode::Captured);
}

// ── HDR output (colour stage C) ─────────────────────────────────────────────
bool Sdl3Platform::enableHdrOutput() {
    return platwin::enableExtendedDynamicRange(nativeWindowHandle());
}
float Sdl3Platform::hdrHeadroom() const {
    return platwin::extendedDynamicRangeHeadroom(nativeWindowHandle());
}
std::string Sdl3Platform::hdrSurfaceDescription() const {
    return platwin::describeHdrSurface(nativeWindowHandle());
}

// ── UI input (ui_input.h) ───────────────────────────────────────────────────
namespace {

uiin::Modifiers modsFrom(SDL_Keymod m) {
    uiin::Modifiers r;
    r.shift = (m & SDL_KMOD_SHIFT) != 0;
    r.ctrl  = (m & SDL_KMOD_CTRL)  != 0;
    r.alt   = (m & SDL_KMOD_ALT)   != 0;
    r.super = (m & SDL_KMOD_GUI)   != 0;
    return r;
}

// SDL reports the IME cursor in CHARACTERS; UI text offsets are UTF-8 bytes.
uint32_t utf8ByteOffset(const char* s, int chars) {
    if (!s || chars <= 0) return 0;
    uint32_t i = 0;
    for (int c = 0; s[i] && c < chars; ++c) {
        ++i;
        while (s[i] && ((unsigned char)s[i] & 0xC0) == 0x80) ++i;
    }
    return i;
}

}  // namespace

// ── Tool windows ────────────────────────────────────────────────────────────
class Sdl3ToolWindow final : public IToolWindow {
public:
    Sdl3ToolWindow(Sdl3Platform* owner, SDL_Window* w) : m_owner(owner), m_window(w) {
        m_owner->m_tools[SDL_GetWindowID(w)] = this;
    }
    ~Sdl3ToolWindow() override {
        m_owner->m_tools.erase(SDL_GetWindowID(m_window));
        if (m_textInputOn) SDL_StopTextInput(m_window);
        SDL_DestroyWindow(m_window);
    }
    void* nativeWindowHandle() const override {
        const SDL_PropertiesID props = SDL_GetWindowProperties(m_window);
#if defined(SDL_PLATFORM_MACOS)
        return SDL_GetPointerProperty(props, SDL_PROP_WINDOW_COCOA_WINDOW_POINTER, nullptr);
#elif defined(SDL_PLATFORM_WIN32)
        return SDL_GetPointerProperty(props, SDL_PROP_WINDOW_WIN32_HWND_POINTER, nullptr);
#elif defined(SDL_PLATFORM_LINUX)
        if (void* surf = SDL_GetPointerProperty(props, SDL_PROP_WINDOW_WAYLAND_SURFACE_POINTER, nullptr))
            return surf;
        return (void*)(uintptr_t)SDL_GetNumberProperty(props, SDL_PROP_WINDOW_X11_WINDOW_NUMBER, 0);
#else
#  error "port: SDL3 tool windows need native window handle retrieval"
#endif
    }
    void* nativeDisplayHandle() const override { return m_owner->nativeDisplayHandle(); }
    void windowSize(int& w, int& h) const override { SDL_GetWindowSize(m_window, &w, &h); }
    void framebufferSize(int& w, int& h) const override { SDL_GetWindowSizeInPixels(m_window, &w, &h); }
    // SDL3 reports the CLIENT area's position.
    void contentOrigin(float& x, float& y) const override {
        int ix = 0, iy = 0; SDL_GetWindowPosition(m_window, &ix, &iy); x = (float)ix; y = (float)iy;
    }
    void setContentOrigin(float x, float y) override {
        SDL_SetWindowPosition(m_window, (int)std::lround(x), (int)std::lround(y));
    }
    void setVisible(bool v) override { if (v) SDL_ShowWindow(m_window); else SDL_HideWindow(m_window); }
    bool closeRequested() const override { return m_close; }
    bool focused() const override { return (SDL_GetWindowFlags(m_window) & SDL_WINDOW_INPUT_FOCUS) != 0; }
    void takeUiEvents(std::vector<uiin::Event>& out) override {
        for (auto& e : m_events) out.push_back(std::move(e));
        m_events.clear();
    }
    void setUiCursor(uiin::Cursor c) override { m_owner->setUiCursor(c); }   // the cursor is global in SDL
    void setTextInput(bool active, float x, float y, float w, float h) override {
        if (active) {
            const SDL_Rect r{ (int)x, (int)y, (int)w, (int)h };
            SDL_SetTextInputArea(m_window, &r, 0);
            if (!m_textInputOn) SDL_StartTextInput(m_window);
        } else if (m_textInputOn) {
            SDL_StopTextInput(m_window);
        }
        m_textInputOn = active;
    }

    std::vector<uiin::Event> m_events;
    bool                     m_close = false;

private:
    Sdl3Platform* m_owner;
    SDL_Window*   m_window;
    bool          m_textInputOn = false;
};

std::unique_ptr<IToolWindow> Sdl3Platform::createToolWindow(const PlatformConfig& cfg) {
    // Hidden until placed: a window that appears and then jumps is the thing
    // every host gets wrong first.
    const SDL_WindowFlags flags = SDL_WINDOW_RESIZABLE | SDL_WINDOW_HIGH_PIXEL_DENSITY
                                | SDL_WINDOW_HIDDEN;
    SDL_Window* w = SDL_CreateWindow(cfg.title.c_str(), cfg.width, cfg.height, flags);
    if (!w) {
        std::printf("[Platform] tool window: SDL_CreateWindow failed: %s\n", SDL_GetError());
        return nullptr;
    }
    return std::make_unique<Sdl3ToolWindow>(this, w);
}

void Sdl3Platform::contentOrigin(float& x, float& y) const {
    int ix = 0, iy = 0;
    if (m_window) SDL_GetWindowPosition(m_window, &ix, &iy);
    x = (float)ix; y = (float)iy;
}

bool Sdl3Platform::globalPointer(float& x, float& y, bool& primaryDown) const {
    const SDL_MouseButtonFlags b = SDL_GetGlobalMouseState(&x, &y);
    primaryDown = (b & SDL_BUTTON_LMASK) != 0;
    return true;
}

void Sdl3Platform::translateUiEvent(const SDL_Event& e) {
    // SDL's queue is process-wide: find which window this event is for, then
    // whose queue that is — the main window's, or a tool window's.
    SDL_WindowID wid = 0;
    switch (e.type) {
    case SDL_EVENT_MOUSE_MOTION:       wid = e.motion.windowID; break;
    case SDL_EVENT_MOUSE_BUTTON_DOWN:
    case SDL_EVENT_MOUSE_BUTTON_UP:    wid = e.button.windowID; break;
    case SDL_EVENT_MOUSE_WHEEL:        wid = e.wheel.windowID;  break;
    case SDL_EVENT_KEY_DOWN:
    case SDL_EVENT_KEY_UP:             wid = e.key.windowID;    break;
    case SDL_EVENT_TEXT_INPUT:         wid = e.text.windowID;   break;
    case SDL_EVENT_TEXT_EDITING:       wid = e.edit.windowID;   break;
    case SDL_EVENT_WINDOW_MOUSE_LEAVE:
    case SDL_EVENT_WINDOW_FOCUS_LOST:
    case SDL_EVENT_WINDOW_CLOSE_REQUESTED: wid = e.window.windowID; break;
    default: return;
    }
    std::vector<uiin::Event>* queue = nullptr;
    Sdl3ToolWindow* tool = nullptr;
    if (m_window && wid == SDL_GetWindowID(m_window)) {
        if (!m_uiInput) return;
        queue = &m_uiEvents;
    } else if (auto it = m_tools.find(wid); it != m_tools.end()) {
        tool = it->second;
        queue = &tool->m_events;
    } else {
        return;
    }

    uiin::Event ev;
    switch (e.type) {
    case SDL_EVENT_WINDOW_CLOSE_REQUESTED:
        if (tool) tool->m_close = true;   // the main window's is handled in pollEvents
        return;
    case SDL_EVENT_MOUSE_MOTION:
        ev.kind = uiin::EventKind::PointerMoved;
        ev.x = e.motion.x; ev.y = e.motion.y;
        break;
    case SDL_EVENT_MOUSE_BUTTON_DOWN:
    case SDL_EVENT_MOUSE_BUTTON_UP:
        ev.kind = uiin::EventKind::PointerButton;
        switch (e.button.button) {
        case SDL_BUTTON_LEFT:   ev.button = uiin::PointerButton::Primary;   break;
        case SDL_BUTTON_RIGHT:  ev.button = uiin::PointerButton::Secondary; break;
        case SDL_BUTTON_MIDDLE: ev.button = uiin::PointerButton::Middle;    break;
        case SDL_BUTTON_X1:     ev.button = uiin::PointerButton::Back;      break;
        case SDL_BUTTON_X2:     ev.button = uiin::PointerButton::Forward;   break;
        default: return;
        }
        ev.pressed = e.button.down;
        ev.x = e.button.x; ev.y = e.button.y;
        ev.mods = modsFrom(SDL_GetModState());
        break;
    case SDL_EVENT_MOUSE_WHEEL: {
        ev.kind = uiin::EventKind::Wheel;
        // SDL3 does not say whether a trackpad or a wheel produced this. Its
        // values are in wheel "lines" (fractional for precise devices), so
        // they go out as lines, unconverted; FLIPPED is undone so positive y
        // always means "content moves down", as on every other backend.
        const float flip = e.wheel.direction == SDL_MOUSEWHEEL_FLIPPED ? -1.0f : 1.0f;
        ev.x = e.wheel.x * flip; ev.y = e.wheel.y * flip;
        ev.unit = uiin::WheelUnit::Line;
        break;
    }
    case SDL_EVENT_WINDOW_MOUSE_LEAVE:
        ev.kind = uiin::EventKind::PointerLeft;
        break;
    case SDL_EVENT_WINDOW_FOCUS_LOST:
        ev.kind = uiin::EventKind::FocusLost;
        break;
    case SDL_EVENT_KEY_DOWN:
    case SDL_EVENT_KEY_UP:
        ev.kind    = uiin::EventKind::Key;
        ev.key     = sdl3keys::fromScancode(e.key.scancode);   // physical position
        ev.pressed = e.key.down;
        ev.repeat  = e.key.repeat;
        ev.mods    = modsFrom(e.key.mod);
        if (ev.key == Key::Unknown) return;
        break;
    case SDL_EVENT_TEXT_INPUT:
        if (!e.text.text) return;
        ev.kind = uiin::EventKind::Text;
        ev.text = e.text.text;
        break;
    case SDL_EVENT_TEXT_EDITING:
        ev.kind   = uiin::EventKind::ImePreedit;
        ev.text   = e.edit.text ? e.edit.text : "";
        ev.cursor = utf8ByteOffset(e.edit.text, e.edit.start);
        break;
    default:
        return;
    }
    queue->push_back(std::move(ev));
}

void Sdl3Platform::takeUiEvents(std::vector<uiin::Event>& out) {
    for (auto& e : m_uiEvents) out.push_back(std::move(e));
    m_uiEvents.clear();
}

void Sdl3Platform::windowSize(int& w, int& h) const {
    if (!m_window) { w = 0; h = 0; return; }
    SDL_GetWindowSize(m_window, &w, &h);   // logical points
}

std::string Sdl3Platform::clipboardText() const {
    char* t = SDL_GetClipboardText();       // never null; "" when empty
    std::string s = t ? t : "";
    SDL_free(t);
    return s;
}

void Sdl3Platform::setClipboardText(const std::string& utf8) {
    SDL_SetClipboardText(utf8.c_str());
}

void Sdl3Platform::setUiCursor(uiin::Cursor cursor) {
    if (cursor == m_cursor) return;
    m_cursor = cursor;
    if (cursor == uiin::Cursor::Hidden) { SDL_HideCursor(); return; }
    SDL_ShowCursor();
    SDL_SystemCursor sys = SDL_SYSTEM_CURSOR_DEFAULT;
    switch (cursor) {
    case uiin::Cursor::Text:       sys = SDL_SYSTEM_CURSOR_TEXT;        break;
    case uiin::Cursor::Hand:       sys = SDL_SYSTEM_CURSOR_POINTER;     break;
    case uiin::Cursor::Crosshair:  sys = SDL_SYSTEM_CURSOR_CROSSHAIR;   break;
    case uiin::Cursor::Move:       sys = SDL_SYSTEM_CURSOR_MOVE;        break;
    case uiin::Cursor::NotAllowed: sys = SDL_SYSTEM_CURSOR_NOT_ALLOWED; break;
    case uiin::Cursor::Wait:       sys = SDL_SYSTEM_CURSOR_WAIT;        break;
    case uiin::Cursor::ResizeEW:   sys = SDL_SYSTEM_CURSOR_EW_RESIZE;   break;
    case uiin::Cursor::ResizeNS:   sys = SDL_SYSTEM_CURSOR_NS_RESIZE;   break;
    case uiin::Cursor::ResizeNWSE: sys = SDL_SYSTEM_CURSOR_NWSE_RESIZE; break;
    case uiin::Cursor::ResizeNESW: sys = SDL_SYSTEM_CURSOR_NESW_RESIZE; break;
    default: break;
    }
    SDL_Cursor*& c = m_cursors[(int)cursor];
    if (!c) c = SDL_CreateSystemCursor(sys);
    if (c) SDL_SetCursor(c);
}

void Sdl3Platform::setTextInput(bool active, float x, float y, float w, float h) {
    if (!m_window) return;
    if (active) {
        const SDL_Rect r{ (int)x, (int)y, (int)w, (int)h };
        SDL_SetTextInputArea(m_window, &r, 0);
        if (!m_textInputOn) SDL_StartTextInput(m_window);
    } else if (m_textInputOn) {
        SDL_StopTextInput(m_window);
    }
    m_textInputOn = active;
}

// ── Main-window control (WO-070 on GLFW; on SDL3 since WO-102) ──────────────
// The same contract as GlfwPlatform's, and found the same way: window events
// are the difference between the window's state after each pump and before
// it, so both backends report the same events in the same order for the same
// change. SDL does send its own window events; using them would make the two
// backends disagree on what a "move" is during a fullscreen switch.
//
// Display modes are reported in PIXELS (modePixelScale 1). SDL's modes are in
// points with a density per mode, and macOS lists a 1x and a 2x mode of the
// same point size: in points they would be indistinguishable.
namespace {

bool isWayland() {
    const char* d = SDL_GetCurrentVideoDriver();
    return d && SDL_strcmp(d, "wayland") == 0;
}

DisplayModeDesc pixelsOf(const SDL_DisplayMode* m) {
    DisplayModeDesc d;
    if (!m) return d;
    const float k = m->pixel_density > 0.0f ? m->pixel_density : 1.0f;
    d.width  = (int)std::lround(m->w * k);
    d.height = (int)std::lround(m->h * k);
    d.refreshMilliHz = m->refresh_rate_numerator > 0 && m->refresh_rate_denominator > 0
        ? (int)((int64_t)m->refresh_rate_numerator * 1000 / m->refresh_rate_denominator)
        : (int)std::lround(m->refresh_rate * 1000.0f);
    return d;
}

// Settle a request before returning, so a state read right after a setter
// sees it, as on GLFW. Bounded by SDL (it gives up after a short timeout).
void settle(SDL_Window* w) { SDL_SyncWindow(w); }

}  // namespace

uint32_t Sdl3Platform::idOf(uint32_t displayId) const {
    if (!displayId) return 0;
    for (size_t i = 0; i < m_displayIds.size(); ++i)
        if (m_displayIds[i] == displayId) return (uint32_t)(i + 1);
    m_displayIds.push_back(displayId);
    return (uint32_t)m_displayIds.size();
}

uint32_t Sdl3Platform::displayOf(uint32_t monitorId) const {
    if (monitorId == 0 || monitorId > m_displayIds.size()) return 0;
    const SDL_DisplayID want = m_displayIds[monitorId - 1];
    int n = 0;
    SDL_DisplayID* all = SDL_GetDisplays(&n);
    bool connected = false;
    for (int i = 0; all && i < n; ++i) if (all[i] == want) connected = true;
    SDL_free(all);
    return connected ? want : 0;
}

bool Sdl3Platform::canExclusiveFullscreen() const {
    return ensureVideo() && !isWayland();   // Wayland gives no mode changes
}
bool Sdl3Platform::canPositionWindow() const {
    return ensureVideo() && !isWayland();   // Wayland lets no client place itself
}

std::vector<MonitorDesc> Sdl3Platform::monitors() {
    std::vector<MonitorDesc> out;
    if (!ensureVideo()) return out;   // listing may precede the window
    int n = 0;
    SDL_DisplayID* all = SDL_GetDisplays(&n);
    const SDL_DisplayID primary = SDL_GetPrimaryDisplay();
    for (int i = 0; all && i < n; ++i) {
        MonitorDesc d;
        d.id = idOf(all[i]);
        const char* name = SDL_GetDisplayName(all[i]);
        d.name = name ? name : "";
        d.primary = all[i] == primary;
        SDL_Rect r{};
        if (SDL_GetDisplayBounds(all[i], &r)) { d.x = r.x; d.y = r.y; d.width = r.w; d.height = r.h; }
        const float cs = SDL_GetDisplayContentScale(all[i]);
        const SDL_DisplayMode* cur = SDL_GetCurrentDisplayMode(all[i]);
        // The scale a UI is drawn at: the content scale (Windows' and Linux's
        // DPI setting) times the mode's pixel density (macOS's 2x).
        d.contentScale = (cs > 0.0f ? cs : 1.0f) * (cur && cur->pixel_density > 0.0f ? cur->pixel_density : 1.0f);
        d.modePixelScale = 1.0f;   // modes below are already pixels
        d.currentMode = pixelsOf(cur);
        out.push_back(d);
    }
    SDL_free(all);
    return out;
}

std::vector<DisplayModeDesc> Sdl3Platform::monitorModes(uint32_t monitorId) {
    std::vector<DisplayModeDesc> out;
    if (!ensureVideo()) return out;
    const SDL_DisplayID d = displayOf(monitorId);
    if (!d) return out;
    int n = 0;
    SDL_DisplayMode** modes = SDL_GetFullscreenDisplayModes(d, &n);
    for (int i = 0; modes && i < n; ++i) {
        const DisplayModeDesc m = pixelsOf(modes[i]);
        bool dup = false;
        for (const DisplayModeDesc& o : out)
            dup = dup || (o.width == m.width && o.height == m.height && o.refreshMilliHz == m.refreshMilliHz);
        if (!dup) out.push_back(m);
    }
    SDL_free(modes);
    // Some drivers list no fullscreen modes (Wayland); the desktop mode is
    // still one a window can be in.
    if (out.empty()) out.push_back(pixelsOf(SDL_GetCurrentDisplayMode(d)));
    return out;
}

bool Sdl3Platform::windowState(WindowState& s) const {
    if (!m_window) return false;
    const SDL_WindowFlags f = SDL_GetWindowFlags(m_window);
    if (f & SDL_WINDOW_FULLSCREEN)
        s.mode = SDL_GetWindowFullscreenMode(m_window) ? WindowMode::ExclusiveFullscreen
                                                       : WindowMode::BorderlessFullscreen;
    else
        s.mode = WindowMode::Windowed;
    SDL_GetWindowPosition(m_window, &s.x, &s.y);
    SDL_GetWindowSize(m_window, &s.width, &s.height);
    SDL_GetWindowSizeInPixels(m_window, &s.widthPixels, &s.heightPixels);
    const float ds = SDL_GetWindowDisplayScale(m_window);
    s.contentScale = ds > 0.0f ? ds : 1.0f;
    s.focused   = (f & SDL_WINDOW_INPUT_FOCUS) != 0;
    s.minimised = (f & SDL_WINDOW_MINIMIZED) != 0;
    s.occluded  = (f & SDL_WINDOW_OCCLUDED) != 0;
    s.visible   = (f & SDL_WINDOW_HIDDEN) == 0;
    // SDL answers "which display" itself: the fullscreen one, else the one
    // holding most of the window.
    SDL_DisplayID d = SDL_GetDisplayForWindow(m_window);
    if (!d) d = SDL_GetPrimaryDisplay();
    s.monitor = idOf(d);
    return true;
}

bool Sdl3Platform::setWindowMode(WindowMode mode, uint32_t monitorId,
                                 const DisplayModeDesc* exclusive) {
    if (!m_window) return false;
    if (mode == WindowMode::Windowed) {
        // SDL keeps the windowed position and size across fullscreen itself.
        if (SDL_GetWindowFlags(m_window) & SDL_WINDOW_FULLSCREEN) {
            if (!SDL_SetWindowFullscreen(m_window, false)) return false;
            settle(m_window);
        }
        return true;
    }
    if (mode == WindowMode::ExclusiveFullscreen && !canExclusiveFullscreen()) return false;
    SDL_DisplayID d = monitorId ? displayOf(monitorId) : 0;
    if (monitorId && !d) return false;                  // asked for one that is gone
    if (!d) d = SDL_GetDisplayForWindow(m_window);
    if (!d) d = SDL_GetPrimaryDisplay();
    if (!d) return false;

    // A window goes fullscreen on the display it is on, so put it there first.
    if (SDL_GetDisplayForWindow(m_window) != d) {
        if (SDL_GetWindowFlags(m_window) & SDL_WINDOW_FULLSCREEN) SDL_SetWindowFullscreen(m_window, false);
        SDL_SetWindowPosition(m_window, SDL_WINDOWPOS_CENTERED_DISPLAY(d), SDL_WINDOWPOS_CENTERED_DISPLAY(d));
        settle(m_window);
    }

    if (mode == WindowMode::BorderlessFullscreen) {
        // Null: the desktop's own mode. Covering the monitor changes nothing
        // the OS has to re-mode.
        if (!SDL_SetWindowFullscreenMode(m_window, nullptr)) return false;
    } else {
        // Exclusive takes the requested mode, or the closest the display
        // lists: exact pixels first, then the nearest refresh. The
        // MODE_CHANGED event and windowState report what it chose.
        int n = 0;
        SDL_DisplayMode** modes = SDL_GetFullscreenDisplayModes(d, &n);
        const SDL_DisplayMode* pick = nullptr;
        if (modes && n > 0) {
            if (exclusive && exclusive->width > 0) {
                long best = -1;
                for (int i = 0; i < n; ++i) {
                    const DisplayModeDesc m = pixelsOf(modes[i]);
                    const long sizeMiss = std::labs((long)m.width * m.height -
                                                    (long)exclusive->width * exclusive->height);
                    const long hzMiss = exclusive->refreshMilliHz > 0
                        ? std::labs((long)m.refreshMilliHz - exclusive->refreshMilliHz) : 0;
                    const long score = sizeMiss * 1000 + hzMiss;
                    if (best < 0 || score < best) { best = score; pick = modes[i]; }
                }
            } else {
                pick = modes[0];   // SDL lists the best (largest, fastest) first
            }
        }
        SDL_DisplayMode chosen{};
        if (pick) chosen = *pick;
        SDL_free(modes);
        if (!pick) return false;
        if (!SDL_SetWindowFullscreenMode(m_window, &chosen)) return false;
    }
    if (!SDL_SetWindowFullscreen(m_window, true)) return false;
    settle(m_window);
    return true;
}

bool Sdl3Platform::setWindowSize(int w, int h) {
    if (!m_window || w <= 0 || h <= 0) return false;
    // The limits are the window's, whoever asks, so a size from code is
    // clamped too, as on GLFW.
    if (m_minW) w = std::max(w, m_minW);
    if (m_minH) h = std::max(h, m_minH);
    if (m_maxW) w = std::min(w, m_maxW);
    if (m_maxH) h = std::min(h, m_maxH);
    if (!SDL_SetWindowSize(m_window, w, h)) return false;
    settle(m_window);
    return true;
}

bool Sdl3Platform::setWindowPosition(int x, int y) {
    if (!m_window || isWayland()) return false;   // Wayland lets no client place itself
    if (!SDL_SetWindowPosition(m_window, x, y)) return false;
    settle(m_window);
    return true;
}

bool Sdl3Platform::setWindowSizeLimits(int minW, int minH, int maxW, int maxH) {
    if (!m_window) return false;
    // SDL takes 0 as "no limit", as this interface does.
    if (!SDL_SetWindowMinimumSize(m_window, std::max(minW, 0), std::max(minH, 0))) return false;
    if (!SDL_SetWindowMaximumSize(m_window, std::max(maxW, 0), std::max(maxH, 0))) return false;
    m_minW = std::max(minW, 0); m_minH = std::max(minH, 0);
    m_maxW = std::max(maxW, 0); m_maxH = std::max(maxH, 0);
    return true;
}

bool Sdl3Platform::setWindowAspect(int numerator, int denominator) {
    if (!m_window) return false;
    const float a = numerator > 0 && denominator > 0 ? (float)numerator / (float)denominator : 0.0f;
    return SDL_SetWindowAspectRatio(m_window, a, a);   // 0, 0: free
}

bool Sdl3Platform::setWindowFlags(uint32_t flags) {
    if (!m_window) return false;
    bool ok = SDL_SetWindowResizable(m_window, (flags & kWindowFixedSize) == 0);
    ok = SDL_SetWindowBordered(m_window, (flags & kWindowNoDecoration) == 0) && ok;
    ok = SDL_SetWindowAlwaysOnTop(m_window, (flags & kWindowAlwaysOnTop) != 0) && ok;
    m_handleClose = (flags & kWindowHandleClose) != 0;
    return platwin::setUserFullscreenEnabled(nativeWindowHandle(),
                                             (flags & kWindowNoUserModeChange) == 0) && ok;
}

bool Sdl3Platform::showWindow(bool visible) {
    if (!m_window) return false;
    const bool ok = visible ? SDL_ShowWindow(m_window) : SDL_HideWindow(m_window);
    settle(m_window);
    return ok;
}

bool Sdl3Platform::focusWindow() {
    if (!m_window) return false;
    return SDL_RaiseWindow(m_window);
}

void Sdl3Platform::gatherWindowEvents() {
    if (!m_window) return;
    WindowState s;
    if (!windowState(s)) return;
    if (m_haveLastState) {
        const WindowState& o = m_lastState;
        using T = WindowEvent::Type;
        auto push = [&](T t) { WindowEvent e; e.type = t; m_windowEvents.push_back(e); return &m_windowEvents.back(); };
        if (s.width != o.width || s.height != o.height ||
            s.widthPixels != o.widthPixels || s.heightPixels != o.heightPixels) {
            auto* e = push(T::Resized);
            e->width = s.width; e->height = s.height; e->a = s.widthPixels; e->b = s.heightPixels;
        }
        if (s.x != o.x || s.y != o.y) { auto* e = push(T::Moved); e->x = s.x; e->y = s.y; }
        if (s.focused != o.focused) push(T::FocusChanged)->a = s.focused ? 1 : 0;
        if (s.minimised != o.minimised) push(T::MinimisedChanged)->a = s.minimised ? 1 : 0;
        if (s.mode != o.mode) push(T::ModeChanged)->a = (int)s.mode;
        if (s.monitor != o.monitor) push(T::MonitorChanged)->monitor = s.monitor;
    }
    m_lastState = s;
    m_haveLastState = true;
    if (!m_closedReported && m_shouldClose) {
        m_closedReported = true;
        WindowEvent e; e.type = WindowEvent::Type::Closed;
        m_windowEvents.push_back(e);
    }
}

void Sdl3Platform::takeWindowEvents(std::vector<WindowEvent>& out) {
    out.insert(out.end(), m_windowEvents.begin(), m_windowEvents.end());
    m_windowEvents.clear();
}
