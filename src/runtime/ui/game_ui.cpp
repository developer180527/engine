// GameUi — see game_ui.h. Compiled only with ENGINE_WITH_GAME_UI.
#include "runtime/ui/game_ui.h"
#include "runtime/renderer_driver.h"

#include "core/logger.h"
#include "render/material_registry.h"
#include "render/renderer_interface.h"
#include "runtime/platform/platform.h"
#include "runtime/platform/ui_input.h"

#include <libgui.h>

#include <algorithm>
#include <cmath>
#include <limits>

namespace {

// Engine Key -> libgui's key number (LIBGUI_KEY_*). 0: libgui has no name for
// it, and no widget takes it.
uint32_t toLibguiKey(Key k) {
    const int v = (int)k;
    if (v >= (int)Key::A && v <= (int)Key::Z)       return LIBGUI_KEY_LETTER('A' + (v - (int)Key::A));
    if (v >= (int)Key::Num0 && v <= (int)Key::Num9) return LIBGUI_KEY_DIGIT(v - (int)Key::Num0);
    if (v >= (int)Key::F1 && v <= (int)Key::F12)    return LIBGUI_KEY_F(1 + v - (int)Key::F1);
    switch (k) {
    case Key::Left:       return LIBGUI_KEY_ARROW_LEFT;
    case Key::Right:      return LIBGUI_KEY_ARROW_RIGHT;
    case Key::Up:         return LIBGUI_KEY_ARROW_UP;
    case Key::Down:       return LIBGUI_KEY_ARROW_DOWN;
    case Key::Home:       return LIBGUI_KEY_HOME;
    case Key::End:        return LIBGUI_KEY_END;
    case Key::PageUp:     return LIBGUI_KEY_PAGE_UP;
    case Key::PageDown:   return LIBGUI_KEY_PAGE_DOWN;
    case Key::Backspace:  return LIBGUI_KEY_BACKSPACE;
    case Key::Delete:     return LIBGUI_KEY_DELETE;
    case Key::Enter:      return LIBGUI_KEY_ENTER;
    case Key::KpEnter:    return LIBGUI_KEY_NUMPAD_ENTER;
    case Key::Tab:        return LIBGUI_KEY_TAB;
    case Key::Escape:     return LIBGUI_KEY_ESCAPE;
    case Key::Space:      return LIBGUI_KEY_SPACE;
    case Key::LeftShift:  return LIBGUI_KEY_SHIFT_LEFT;
    case Key::RightShift: return LIBGUI_KEY_SHIFT_RIGHT;
    case Key::LeftCtrl:   return LIBGUI_KEY_CTRL_LEFT;
    case Key::RightCtrl:  return LIBGUI_KEY_CTRL_RIGHT;
    case Key::LeftAlt:    return LIBGUI_KEY_ALT_LEFT;
    case Key::RightAlt:   return LIBGUI_KEY_ALT_RIGHT;
    case Key::LeftSuper:  return LIBGUI_KEY_SUPER_LEFT;
    case Key::RightSuper: return LIBGUI_KEY_SUPER_RIGHT;
    default:              return 0;
    }
}

LibguiModifiers toLibguiMods(const uiin::Modifiers& m) {
    LibguiModifiers r{};
    r.shift = m.shift; r.ctrl = m.ctrl; r.alt = m.alt; r.logo = m.super;
    return r;
}

// libgui's cursor numbers (LibguiPlatformOutput::cursor) -> the window's.
uint32_t toLibguiButton(uiin::PointerButton b) {
    return b == uiin::PointerButton::Primary   ? LIBGUI_BUTTON_PRIMARY
         : b == uiin::PointerButton::Secondary ? LIBGUI_BUTTON_SECONDARY
         : b == uiin::PointerButton::Middle    ? LIBGUI_BUTTON_MIDDLE
         : b == uiin::PointerButton::Back      ? LIBGUI_BUTTON_BACK
                                               : LIBGUI_BUTTON_FORWARD;
}

uint32_t toLibguiWheel(uiin::WheelUnit u) {
    return u == uiin::WheelUnit::Pixel ? LIBGUI_WHEEL_PIXEL
         : u == uiin::WheelUnit::Page  ? LIBGUI_WHEEL_PAGE
                                       : LIBGUI_WHEEL_LINE;
}

uiin::Cursor toUiCursor(uint32_t c) {
    switch (c) {
    case 1: return uiin::Cursor::Hand;
    case 2: return uiin::Cursor::ResizeEW;
    case 3: return uiin::Cursor::ResizeNS;
    case 4: return uiin::Cursor::ResizeNWSE;
    case 5: case 6: return uiin::Cursor::Move;
    case 7: return uiin::Cursor::Text;
    case 8: return uiin::Cursor::Crosshair;
    default: return uiin::Cursor::Arrow;
    }
}

// The PC convention (game_ui.h): Windows' own on Windows, Linux's elsewhere.
constexpr int32_t kKeymap =
#if defined(_WIN32)
    LIBGUI_PLATFORM_WINDOWS;
#else   // any OS: every other one gets the Linux PC keymap, macOS included (game_ui.h)
    LIBGUI_PLATFORM_LINUX;
#endif

}  // namespace

GameUi::GameUi(IRenderer* renderer, IPlatform* platform, const void* font, size_t fontSize)
    : m_renderer(renderer), m_platform(platform) {
    if (!font || !fontSize) { m_error = "no font"; return; }
    m_ui = libgui_ui_new((const uint8_t*)font, (uint64_t)fontSize);
    if (!m_ui) {
        const char* why = libgui_last_error();
        m_error = std::string("libgui refused the font: ") + (why ? why : "no reason given");
        return;
    }
    if (libgui_install_keymap(m_ui, kKeymap) != 0) {
        const char* why = libgui_last_error();
        m_error = std::string("libgui refused its keymap: ") + (why ? why : "no reason given");
        libgui_ui_free(m_ui);
        m_ui = nullptr;
        return;
    }
    m_drawn = m_renderer && m_renderer->prepareUi(m_ui);
    if (m_platform) m_platform->enableUiInput(true);
}

void GameUi::useDriver(RendererDriver* driver, uint32_t surface, MaterialRegistry* materials) {
    if (!m_ui || !driver) return;
    if (m_renderer) m_renderer->releaseUi(m_ui);   // what IRenderer prepared goes
    m_driver = driver;
    m_surface = surface;
    m_materials = materials;
    m_drawn = RendererDriver::prepareUi(m_ui);
}

// This frame's UI to whichever renderer draws it.
void GameUi::submit() {
    if (!m_drawn) return;
    if (m_driver) m_driver->submitUi(m_ui, m_surface);
    else m_renderer->submitUi(m_ui);
}

GameUi::~GameUi() {
    while (!m_panels.empty()) destroyPanel(m_panels.back().id);
    while (!m_images.empty()) destroyImage(m_images.back());
    if (m_platform) m_platform->enableUiInput(false);
    if (!m_ui) return;
    if (m_driver) m_driver->forgetUi(m_ui);
    else if (m_renderer) m_renderer->releaseUi(m_ui);   // its atlas textures, before the Ui goes
    libgui_ui_free(m_ui);
}

// The window's UI events, kept for the next frame built. A game that stops
// building with input waiting would keep them forever: past this many the
// rest are dropped, and it is said once.
constexpr size_t kMaxPendingEvents = 4096;

void GameUi::collectInput() {
    if (!m_platform) return;
    m_platform->takeUiEvents(m_scratch);
    routeWindowEvents(m_scratch);
}

void GameUi::routeWindowEvents(std::vector<uiin::Event>& events) {
    for (uiin::Event& e : events) {
        if (!routePointer(e)) continue;   // a panel's
        if (m_pending.size() >= kMaxPendingEvents) {
            if (!m_droppedSaid) {
                LOG_WARN("UI", "UI input is waiting and no UI frame is built to take it: events dropped "
                               "(build a frame when engUiNeedsFrame says so)");
                m_droppedSaid = true;
            }
            break;
        }
        m_pending.push_back(std::move(e));
    }
    events.clear();
}

bool GameUi::needsFrame(float width, float height, float scale) {
    if (!m_ui || m_inFrame) return false;
    collectInput();
    if (!m_frames || !m_pending.empty()) return true;
    if (std::max(width, 1.0f) != m_lastW || std::max(height, 1.0f) != m_lastH ||
        (scale > 0.0f ? scale : 1.0f) != m_lastScale)
        return true;
    const float elapsed = std::chrono::duration<float>(std::chrono::steady_clock::now() - m_last).count();
    return libgui_needs_frame(m_ui, elapsed) != 0;   // pushNav's keys, or a repaint asked for
}

LibguiUi* GameUi::beginFrame(float width, float height, float scale) {
    if (!m_ui || m_inFrame) return nullptr;
    collectInput();
    pushEvents(m_pending);
    const auto now = std::chrono::steady_clock::now();
    // The first frame, and one after a long gap (a hidden menu, a debugger
    // stop), animate as one 60 Hz step rather than jump.
    float dt = 1.0f / 60.0f;
    if (m_frames) dt = std::clamp(std::chrono::duration<float>(now - m_last).count(), 0.0f, 0.25f);
    m_last = now;
    m_lastW = std::max(width, 1.0f);
    m_lastH = std::max(height, 1.0f);
    m_lastScale = scale > 0.0f ? scale : 1.0f;
    libgui_begin_frame(m_ui, m_lastW, m_lastH, m_lastScale, dt);
    m_inFrame = true;
    m_begunThisFrame = true;
    return m_ui;
}

double GameUi::wakeInSeconds() const {
    if (!m_ui || !m_frames || m_repaintAfter < 0.0f) return std::numeric_limits<double>::infinity();
    const double since = std::chrono::duration<double>(std::chrono::steady_clock::now() - m_last).count();
    return std::max(0.0, (double)m_repaintAfter - since);
}

bool GameUi::endFrame() {
    if (!m_inFrame) return false;
    libgui_end_frame(m_ui);
    m_inFrame = false;
    ++m_frames;
    LibguiPlatformOutput out{};
    libgui_frame_platform(m_ui, &out);
    m_wantsPointer = out.wants_pointer != 0;
    m_wantsKeyboard = out.wants_keyboard != 0;
    m_repaintAfter = out.repaint_after;
    ++m_revision;
    if (m_platform && out.cursor != m_cursor) {
        // Only on a change: a game that hides or captures its cursor keeps it
        // until its UI asks for a shape.
        m_platform->setUiCursor(toUiCursor(out.cursor));
        m_cursor = out.cursor;
    }
    ++m_shown;
    submit();
    return true;
}

void GameUi::frameDone() {
    if (m_inFrame) {
        if (!m_leftOpenSaid) {
            LOG_WARN("UI", "a UI frame was begun and not ended: ended at the frame's end "
                           "(engUiEndFrame after building it)");
            m_leftOpenSaid = true;
        }
        endFrame();
    }
    for (Panel& p : m_panels) {
        if (!p.inFrame) continue;
        if (!m_leftOpenSaid) {
            LOG_WARN("UI", "a UI panel's frame was begun and not ended: ended at the frame's end "
                           "(engUiEndPanelFrame after building it)");
            m_leftOpenSaid = true;
        }
        endPanelFrame(p.id);
    }
    if (!m_begunThisFrame) {
        collectInput();   // kept for the next frame built
        // The last frame again: its mesh is libgui's until the next begin.
        if (m_frames) {
            ++m_shown;
            submit();
        }
    }
    m_begunThisFrame = false;
}

void GameUi::pushEvents(std::vector<uiin::Event>& events) {
    if (!m_ui) { events.clear(); return; }
    for (const uiin::Event& e : events) {
        switch (e.kind) {
        case uiin::EventKind::PointerMoved:
            libgui_push_pointer_moved(m_ui, e.x, e.y);
            break;
        case uiin::EventKind::PointerButton:
            libgui_push_modifiers(m_ui, toLibguiMods(e.mods));
            libgui_push_pointer_moved(m_ui, e.x, e.y);
            libgui_push_pointer_button(m_ui, toLibguiButton(e.button), e.pressed ? 1 : 0);
            break;
        case uiin::EventKind::PointerLeft:
            libgui_push_pointer_left(m_ui);
            break;
        case uiin::EventKind::Wheel:
            libgui_push_wheel(m_ui, e.x, e.y, toLibguiWheel(e.unit));
            break;
        case uiin::EventKind::Key:
            m_mods = (uint8_t)((e.mods.shift ? 1 : 0) | (e.mods.ctrl ? 2 : 0) |
                               (e.mods.alt ? 4 : 0) | (e.mods.super ? 8 : 0));
            libgui_push_modifiers(m_ui, toLibguiMods(e.mods));
            if (uint32_t k = toLibguiKey(e.key))
                libgui_push_key(m_ui, k, e.pressed ? 1 : 0, e.repeat ? 1 : 0);
            break;
        case uiin::EventKind::Text:
            libgui_push_text(m_ui, e.text.c_str());
            break;
        case uiin::EventKind::ImePreedit:
            libgui_push_ime_preedit(m_ui, e.text.c_str(), e.cursor);
            break;
        case uiin::EventKind::FocusLost:
            libgui_push_focus_lost(m_ui);
            break;
        }
    }
    events.clear();
}

void GameUi::pushNav(UiNav nav, bool pressed) {
    if (!m_ui) return;
    // As the keys the PC keymap binds: Tab, Shift+Tab, Space, Escape. libgui's
    // C API takes no action directly (its Rust core does: WO-067's note).
    uint32_t key = 0;
    bool shift = false;
    switch (nav) {
    case UiNav::Next:     key = LIBGUI_KEY_TAB;               break;
    case UiNav::Previous: key = LIBGUI_KEY_TAB; shift = true; break;
    case UiNav::Accept:   key = LIBGUI_KEY_SPACE;             break;
    case UiNav::Back:     key = LIBGUI_KEY_ESCAPE;            break;
    }
    LibguiModifiers m{};
    m.shift = shift;
    libgui_push_modifiers(m_ui, m);
    libgui_push_key(m_ui, key, pressed ? 1 : 0, 0);
    LibguiModifiers keyboard{};   // the keyboard's own state again
    keyboard.shift = m_mods & 1; keyboard.ctrl = (m_mods >> 1) & 1;
    keyboard.alt = (m_mods >> 2) & 1; keyboard.logo = (m_mods >> 3) & 1;
    libgui_push_modifiers(m_ui, keyboard);
}

// ── Panels ──────────────────────────────────────────────────────────────────
GameUi::Panel* GameUi::findPanel(uint32_t id) {
    for (Panel& p : m_panels)
        if (p.id == id) return &p;
    return nullptr;
}

const GameUi::Panel* GameUi::findPanel(uint32_t id) const {
    for (const Panel& p : m_panels)
        if (p.id == id) return &p;
    return nullptr;
}

// A panel behind the contract: an offscreen surface its UI is drawn into, and
// a material whose base colour names it (contract 5). Its surface, with the
// material's id in `material`; 0 when refused, said in the log.
uint32_t GameUi::driverPanel(LibguiUi* ui, uint32_t width, uint32_t height, uint32_t& material) {
    material = 0;
    if (!(m_driver->provider()->caps & ENG_RENDERER_CAP_SURFACE_TEXTURE) || !m_materials) {
        LOG_ERROR("UI", "a world panel is refused: renderer '%s' samples no surface (CAP_SURFACE_TEXTURE)",
                  m_driver->provider()->name);
        return 0;
    }
    std::string why;
    const uint32_t surface = m_driver->createOffscreen(width, height, why);
    if (!surface) {
        LOG_ERROR("UI", "a world panel is refused: no %ux%u surface for it: %s", width, height, why.c_str());
        return 0;
    }
    // Fully rough and not metal, as IRenderer's: a screen in the world, lit
    // like the surfaces around it, with no highlight across its text.
    const float white[4] = {1.0f, 1.0f, 1.0f, 1.0f};
    Material m = Material::standard(white, 1.0f, 0.0f);
    for (Material::TextureBind& t : m.textureBinds)
        if (t.name == "baseColor") t.path = "engine://surface/" + std::to_string(surface);
    const MaterialHandle h = RendererDriver::prepareUi(ui) ? m_materials->addMaterial(std::move(m), "a UI panel")
                                                           : MaterialHandle{};
    if (!h.valid()) {
        LOG_ERROR("UI", "a world panel is refused: its UI or material could not be made");
        m_driver->destroySurface(surface);
        return 0;
    }
    material = h.id;
    return surface;
}

uint32_t GameUi::createPanel(float width, float height, float scale, PanelPlace place,
                             uint32_t& material, std::string& error) {
    material = 0;
    if (!m_ui) { error = "the UI could not be made"; return 0; }
    if (m_panels.size() >= kMaxPanels) {
        error = "at most " + std::to_string(kMaxPanels) + " UI panels at once";
        return 0;
    }
    if (!(width >= 1.0f && height >= 1.0f && scale > 0.0f)) {
        error = "a panel is at least 1x1 units at a scale above 0";
        return 0;
    }
    const float pw = std::ceil(width * scale), ph = std::ceil(height * scale);
    if (pw > 4096.0f || ph > 4096.0f) {
        error = "a panel is at most 4096 pixels a side (width or height times scale)";
        return 0;
    }
    LibguiUi* ui = libgui_ui_new_sharing_fonts(m_ui);   // the screen's font, not a second copy
    if (!ui) {
        const char* why = libgui_last_error();
        error = std::string("libgui made no panel: ") + (why ? why : "no reason given");
        return 0;
    }
    if (libgui_install_keymap(ui, kKeymap) != 0) {
        const char* why = libgui_last_error();
        error = std::string("libgui refused the panel's keymap: ") + (why ? why : "no reason given");
        libgui_ui_free(ui);
        return 0;
    }
    // No material: the caller refuses it (engUiCreatePanel: REFUSED).
    uint32_t surface = 0;
    if (m_driver && m_drawn) surface = driverPanel(ui, uint32_t(pw), uint32_t(ph), material);
    else if (m_drawn) material = m_renderer->prepareUiPanel(ui, (uint16_t)pw, (uint16_t)ph);
    Panel p;
    p.id = m_nextPanel++;
    p.ui = ui;
    p.width = width;
    p.height = height;
    p.scale = scale;
    p.place = place;
    p.material = material;
    p.surface = surface;
    m_panels.push_back(p);
    return p.id;
}

bool GameUi::destroyPanel(uint32_t id) {
    for (auto it = m_panels.begin(); it != m_panels.end(); ++it) {
        if (it->id != id) continue;
        if (m_hoverPanel == id) m_hoverPanel = 0;
        if (m_capturePanel == id) { m_capturePanel = 0; m_panelButtons = 0; }
        if (m_driver) {
            m_driver->forgetUi(it->ui);
            if (it->surface) m_driver->destroySurface(it->surface);
            if (it->material && m_materials) m_materials->removeMaterial(MaterialHandle{it->material});
        } else if (m_renderer) {
            m_renderer->releaseUi(it->ui);   // its texture, material and atlas
        }
        libgui_ui_free(it->ui);
        m_panels.erase(it);
        return true;
    }
    return false;
}

LibguiUi* GameUi::beginPanelFrame(uint32_t id) {
    Panel* p = findPanel(id);
    if (!p || p->inFrame) return nullptr;
    collectInput();   // the window's pointer, routed to this panel before its frame
    const auto now = std::chrono::steady_clock::now();
    float dt = 1.0f / 60.0f;
    if (p->frames) dt = std::clamp(std::chrono::duration<float>(now - p->last).count(), 0.0f, 0.25f);
    p->last = now;
    libgui_begin_frame(p->ui, p->width, p->height, p->scale, dt);
    p->inFrame = true;
    return p->ui;
}

bool GameUi::endPanelFrame(uint32_t id) {
    Panel* p = findPanel(id);
    if (!p || !p->inFrame) return false;
    libgui_end_frame(p->ui);
    p->inFrame = false;
    ++p->frames;
    ++m_revision;
    p->queued = 0;
    if (m_drawn && p->material) {   // into its texture, once
        if (m_driver) m_driver->submitUi(p->ui, p->surface, /*ownBackground*/ true);
        else m_renderer->submitUi(p->ui);
    }
    return true;
}

bool GameUi::panelNeedsFrame(uint32_t id) {
    Panel* p = findPanel(id);
    if (!p || p->inFrame) return false;
    collectInput();
    if (!p->frames) return true;
    const float elapsed = std::chrono::duration<float>(std::chrono::steady_clock::now() - p->last).count();
    return libgui_needs_frame(p->ui, elapsed) != 0;
}

float GameUi::panelWidth(uint32_t id) const { const Panel* p = findPanel(id); return p ? p->width : 0.0f; }
float GameUi::panelHeight(uint32_t id) const { const Panel* p = findPanel(id); return p ? p->height : 0.0f; }
float GameUi::panelScale(uint32_t id) const { const Panel* p = findPanel(id); return p ? p->scale : 0.0f; }
uint64_t GameUi::panelFramesBuilt(uint32_t id) const { const Panel* p = findPanel(id); return p ? p->frames : 0; }

bool GameUi::pickOn(const Panel& p, float x, float y, bool bounded, float& px, float& py) {
    float t = 0, u = 0, v = 0;
    if (!m_picker || !m_picker(x, y, p.place, bounded, t, u, v)) return false;
    px = u * p.width;
    py = v * p.height;
    return true;
}

uint32_t GameUi::pickPanel(float x, float y, float& px, float& py) {
    if (!m_picker) return 0;
    uint32_t best = 0;
    float bestT = 2.0f;
    for (const Panel& p : m_panels) {
        float t = 0, u = 0, v = 0;
        if (!m_picker(x, y, p.place, true, t, u, v) || t >= bestT) continue;
        best = p.id;
        bestT = t;
        px = u * p.width;
        py = v * p.height;
    }
    return best;
}

void GameUi::toPanel(Panel& p, const uiin::Event& e, float px, float py) {
    if (p.queued >= kMaxPendingEvents) {
        if (!m_droppedSaid) {
            LOG_WARN("UI", "UI input is waiting and no UI frame is built to take it: events dropped "
                           "(build a panel's frame when engUiPanelNeedsFrame says so)");
            m_droppedSaid = true;
        }
        return;
    }
    switch (e.kind) {
    case uiin::EventKind::PointerMoved:
        libgui_push_pointer_moved(p.ui, px, py);
        break;
    case uiin::EventKind::PointerButton:
        libgui_push_modifiers(p.ui, toLibguiMods(e.mods));
        libgui_push_pointer_moved(p.ui, px, py);
        libgui_push_pointer_button(p.ui, toLibguiButton(e.button), e.pressed ? 1 : 0);
        break;
    case uiin::EventKind::Wheel:
        libgui_push_wheel(p.ui, e.x, e.y, toLibguiWheel(e.unit));
        break;
    default:
        return;
    }
    ++p.queued;
}

void GameUi::leavePanel(uint32_t id) {
    if (Panel* p = findPanel(id)) {
        libgui_push_pointer_left(p->ui);
        ++p->queued;
    }
    if (m_hoverPanel == id) m_hoverPanel = 0;
}

bool GameUi::routePointer(const uiin::Event& e) {
    if (m_panels.empty()) return true;
    float px = 0, py = 0;
    switch (e.kind) {
    case uiin::EventKind::PointerMoved: {
        if (Panel* c = findPanel(m_capturePanel)) {   // a drag: the panel holding it, past its edge too
            if (pickOn(*c, e.x, e.y, false, px, py)) toPanel(*c, e, px, py);
            return true;
        }
        if (m_wantsPointer) { leavePanel(m_hoverPanel); return true; }   // over the screen's UI
        const uint32_t id = pickPanel(e.x, e.y, px, py);
        if (id != m_hoverPanel) leavePanel(m_hoverPanel);
        m_hoverPanel = id;
        if (Panel* p = findPanel(id)) toPanel(*p, e, px, py);
        return true;
    }
    case uiin::EventKind::PointerButton: {
        const uint32_t bit = 1u << (uint32_t)e.button;
        if (Panel* c = findPanel(m_capturePanel)) {
            if (pickOn(*c, e.x, e.y, false, px, py)) toPanel(*c, e, px, py);
            else toPanel(*c, e, -1.0f, -1.0f);   // off its plane: the release still arrives
            if (e.pressed) m_panelButtons |= bit;
            else m_panelButtons &= ~bit;
            if (!m_panelButtons) m_capturePanel = 0;
            return false;
        }
        if (m_wantsPointer || !e.pressed) return true;
        const uint32_t id = pickPanel(e.x, e.y, px, py);
        Panel* p = findPanel(id);
        if (!p) return true;
        if (id != m_hoverPanel) leavePanel(m_hoverPanel);
        m_hoverPanel = id;
        toPanel(*p, e, px, py);
        m_capturePanel = id;
        m_panelButtons = bit;
        return false;
    }
    case uiin::EventKind::Wheel: {
        const uint32_t id = m_capturePanel ? m_capturePanel : (m_wantsPointer ? 0 : m_hoverPanel);
        Panel* p = findPanel(id);
        if (!p) return true;
        toPanel(*p, e, 0, 0);
        return false;
    }
    case uiin::EventKind::PointerLeft:
        leavePanel(m_hoverPanel);
        return true;
    case uiin::EventKind::FocusLost:
        for (Panel& p : m_panels) libgui_push_focus_lost(p.ui);
        m_capturePanel = 0;
        m_panelButtons = 0;
        return true;
    default:
        return true;
    }
}

// ── Images ──────────────────────────────────────────────────────────────────
uint64_t GameUi::createImage(uint32_t width, uint32_t height, const void* rgba, std::string& error) {
    if (!width || !height || !rgba) { error = "an image needs a width, a height and its pixels"; return 0; }
    if (width > 16384 || height > 16384) { error = "an image is at most 16384 pixels a side"; return 0; }
    if ((!m_renderer && !m_driver) || !m_drawn) { error = "no renderer draws this UI, so it shows no image"; return 0; }
    if (m_images.size() >= kMaxImages) {
        error = "at most " + std::to_string(kMaxImages) + " UI images at once";
        return 0;
    }
    const uint64_t id = m_driver ? m_driver->createUiImage(width, height, rgba)
                                 : m_renderer->createUiImage((uint16_t)width, (uint16_t)height, rgba);
    if (!id) { error = "the renderer refused the image (see the log)"; return 0; }
    m_images.push_back(id);
    ++m_revision;
    return id;
}

bool GameUi::destroyImage(uint64_t image) {
    auto it = std::find(m_images.begin(), m_images.end(), image);
    if (it == m_images.end()) return false;
    if (m_driver) m_driver->destroyUiImage(image);
    else if (m_renderer) m_renderer->destroyUiImage(image);
    m_images.erase(it);
    ++m_revision;
    return true;
}

bool GameUi::hasImage(uint64_t image) const {
    return image && std::find(m_images.begin(), m_images.end(), image) != m_images.end();
}
