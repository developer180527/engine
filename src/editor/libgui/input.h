#pragma once
// ── The libgui editor's input: the engine's UI events <-> libgui (WO-105) ────
//
// libgui owns no window and binds no keys. The engine's IPlatform (SDL3, GLFW,
// headless) turns native events into runtime/platform/ui_input.h once; this
// file hands them to libgui, and libgui's requests (cursor, text input,
// clipboard) back. It names neither SDL nor GLFW. First written for the
// owner's sandbox (experiments/libgui_sandbox/libgui_platform.h).
#include "runtime/platform/platform.h"

#include <libgui.hpp>

#include <string>
#include <vector>

namespace edlg {

// Engine Key -> libgui's key numbers (libgui.h's LIBGUI_KEY_*). 0 = a key
// libgui has no name for; such keys still reach shortcuts, just not widgets.
inline uint32_t toLibguiKey(Key k) {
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

inline LibguiModifiers toLibguiMods(const uiin::Modifiers& m) {
    return LibguiModifiers{ (uint8_t)m.shift, (uint8_t)m.ctrl, (uint8_t)m.alt, (uint8_t)m.super };
}

// libgui's own text-editing chords (word jumps, line start/end...) follow a
// platform convention too. libgui ships Mac/Windows/Linux tables and decides
// nothing: the ENGINE says which convention this platform follows.
inline int32_t libguiKeymapFor(uiin::KeyboardConvention c) {
    if (c == uiin::KeyboardConvention::Apple) return LIBGUI_PLATFORM_MAC;
#if defined(_WIN32)
    return LIBGUI_PLATFORM_WINDOWS;
#else
    return LIBGUI_PLATFORM_LINUX;   // the PC convention everywhere else
#endif
}

// On a Mac, Ctrl+click is the right click: a primary press with Ctrl held
// becomes a secondary press, and its release a secondary release. `held`
// remembers, across frames, that the press was turned. Elsewhere Ctrl+click
// stays a Ctrl+click (multi-select, as the platform has it).
inline void ctrlClickIsRightClick(std::vector<uiin::Event>& events, uiin::KeyboardConvention c, bool& held) {
    if (c != uiin::KeyboardConvention::Apple) return;
    for (auto& e : events) {
        if (e.kind != uiin::EventKind::PointerButton || e.button != uiin::PointerButton::Primary) continue;
        if (e.pressed && e.mods.ctrl) held = true;
        else if (!e.pressed && !held) continue;
        else if (!e.pressed) held = false;
        else continue;
        e.button = uiin::PointerButton::Secondary;
        e.mods.ctrl = false;
    }
}

// Feed one frame's UI events to libgui. Key events are also returned to the
// caller (in `keys`) so it can offer them to its shortcut map.
inline void feed(libgui::Ui& ui, std::vector<uiin::Event>& events,
                 std::vector<uiin::Event>* keys = nullptr) {
    for (auto& e : events) {
        switch (e.kind) {
        case uiin::EventKind::PointerMoved:
            ui.pointer_moved(e.x, e.y);
            break;
        case uiin::EventKind::PointerButton: {
            ui.modifiers(toLibguiMods(e.mods));
            ui.pointer_moved(e.x, e.y);
            const uint32_t b =
                e.button == uiin::PointerButton::Primary   ? LIBGUI_BUTTON_PRIMARY
              : e.button == uiin::PointerButton::Secondary ? LIBGUI_BUTTON_SECONDARY
              : e.button == uiin::PointerButton::Middle    ? LIBGUI_BUTTON_MIDDLE
              : e.button == uiin::PointerButton::Back      ? LIBGUI_BUTTON_BACK
                                                           : LIBGUI_BUTTON_FORWARD;
            ui.pointer_button(b, e.pressed);
            break;
        }
        case uiin::EventKind::PointerLeft:
            ui.pointer_left();
            break;
        case uiin::EventKind::Wheel:
            ui.wheel(e.x, e.y, e.unit == uiin::WheelUnit::Pixel ? LIBGUI_WHEEL_PIXEL
                             : e.unit == uiin::WheelUnit::Page  ? LIBGUI_WHEEL_PAGE
                                                                : LIBGUI_WHEEL_LINE);
            break;
        case uiin::EventKind::Key:
            ui.modifiers(toLibguiMods(e.mods));
            if (uint32_t k = toLibguiKey(e.key)) ui.key(k, e.pressed, e.repeat);
            if (keys) keys->push_back(e);
            break;
        case uiin::EventKind::Text:
            ui.text(e.text.c_str());
            break;
        case uiin::EventKind::ImePreedit:
            libgui_push_ime_preedit(ui.raw(), e.text.c_str(), e.cursor);
            break;
        case uiin::EventKind::FocusLost:
            ui.focus_lost();
            break;
        }
    }
    events.clear();
}

// libgui's cursor numbers are its Cursor enum's order (libgui/src/input.rs);
// the C header does not name them, so they are pinned here, in one place.
inline uiin::Cursor toUiCursor(uint32_t c) {
    switch (c) {
    case 1: return uiin::Cursor::Hand;         // Pointer
    case 2: return uiin::Cursor::ResizeEW;     // ResizeHorizontal
    case 3: return uiin::Cursor::ResizeNS;     // ResizeVertical
    case 4: return uiin::Cursor::ResizeNWSE;   // ResizeDiagonal
    case 5: case 6: return uiin::Cursor::Move; // Grab, Grabbing
    case 7: return uiin::Cursor::Text;
    default: return uiin::Cursor::Arrow;
    }
}

// Carry out what libgui asked of the host after a frame.
inline void applyOutput(libgui::Ui& ui, IPlatform& platform) {
    const LibguiPlatformOutput po = ui.platform();
    platform.setUiCursor(toUiCursor(po.cursor));
    platform.setTextInput(po.has_text_input != 0, po.text_input_x, po.text_input_y,
                          po.text_input_w, po.text_input_h);
    if (po.has_copied_text && ui.copied_text()) platform.setClipboardText(ui.copied_text());
    if (po.paste_requested) {
        const std::string clip = platform.clipboardText();
        if (!clip.empty()) ui.paste(clip.c_str());
    }
}

// The same for a tool window: the cursor and the text field are its own; the
// clipboard is the platform's.
inline void applyOutput(libgui::Ui& ui, IToolWindow& window, IPlatform& platform) {
    const LibguiPlatformOutput po = ui.platform();
    window.setUiCursor(toUiCursor(po.cursor));
    window.setTextInput(po.has_text_input != 0, po.text_input_x, po.text_input_y, po.text_input_w, po.text_input_h);
    if (po.has_copied_text && ui.copied_text()) platform.setClipboardText(ui.copied_text());
    if (po.paste_requested) {
        const std::string clip = platform.clipboardText();
        if (!clip.empty()) ui.paste(clip.c_str());
    }
}

}  // namespace edlg
