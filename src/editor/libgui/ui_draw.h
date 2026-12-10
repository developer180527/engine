#pragma once
// ── EditorUiDraw — the libgui editor's frames, to the renderer (WO-099) ─────
// Every window's finished libgui frame is handed to the renderer behind the
// contract (EngineRuntime::rendererDriver) as a UI draw list over that
// window's surface: the main window's (the runtime's), and one window surface
// per torn-off panel's OS window (a tool window). No GPU API here: the
// renderer draws them, after the frame's views, so a UI showing the Scene or
// Game View (EditorViews) shows this frame's picture.
#include <libgui.h>

#include <cstdint>
#include <map>
#include <string>

class EngineRuntime;
class RendererDriver;

class EditorUiDraw {
public:
    EditorUiDraw() = default;
    ~EditorUiDraw();
    EditorUiDraw(const EditorUiDraw&) = delete;
    EditorUiDraw& operator=(const EditorUiDraw&) = delete;

    // False with `error`: no renderer attached, or one that draws no UI.
    bool init(EngineRuntime& rt, std::string& error);
    void shutdown();

    // A Ui this draws: once after it is made, and before it is freed.
    void prepareUi(LibguiUi* ui);
    void releaseUi(LibguiUi* ui);

    // The main window's finished frame, on a clear of libgui's background
    // colour. Call after libgui_end_frame.
    void drawMain(LibguiUi* ui);

    // How many tool windows the renderer can draw: the UIs it takes a frame
    // (its table's max_ui_count) less the main window's, the game's and the
    // game's world panels'. Set by init.
    uint32_t maxWindows() const { return m_maxWindows; }
    // A tool window's surface: a slot, 0 when no more can be drawn. Its
    // surface is made at its first draw and sized to the window's pixels.
    // Remove it before the OS window goes, and keep the window a few frames
    // more: the GPU may still be presenting to it.
    uint32_t addWindow();
    void drawWindow(uint32_t slot, LibguiUi* ui, void* nativeWindow, void* nativeDisplay, uint32_t fbWidth,
                    uint32_t fbHeight);
    void removeWindow(uint32_t slot);

private:
    uint32_t m_maxWindows = 0;
    struct Window { uint32_t surface = 0, w = 0, h = 0; };
    EngineRuntime* m_rt = nullptr;
    RendererDriver* driver() const;
    std::map<uint32_t, Window> m_windows;   // by slot
};
