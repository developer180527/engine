#pragma once
// ── EditorUiDraw — the libgui editor's frames, drawn with bgfx (WO-105) ─────
// The one place the libgui editor touches the GPU API: the renderer's libgui
// drawer (render/ui/libgui_bgfx.h, the game UI's too) over the main window's
// backbuffer, and the Scene and Game views' render targets as the textures
// libgui shows (libgui_viewport). The header names no bgfx, so the editor's
// other files stay out of the GPU seam (scripts/check_gpu_seam.py).
//
// Views from 200: after every renderer view, so the scene and game targets
// are finished before the UI samples them. The main window is view 200; each
// torn-off panel's OS window (a tool window) is one more, drawn into a
// framebuffer on that window's own swapchain.
#include <libgui.h>

#include <cstdint>
#include <memory>
#include <string>

class IRenderer;

class EditorUiDraw {
public:
    EditorUiDraw();
    ~EditorUiDraw();
    EditorUiDraw(const EditorUiDraw&) = delete;
    EditorUiDraw& operator=(const EditorUiDraw&) = delete;

    // False with `error` naming what libgui's renderer refused.
    bool init(std::string& error);
    void shutdown();

    // A Ui this draws: once after it is made, and before it is freed.
    void prepareUi(LibguiUi* ui);
    void releaseUi(LibguiUi* ui);

    // The ids libgui draws the two views' targets by.
    uint64_t sceneTexture() const { return m_sceneTex; }
    uint64_t gameTexture() const { return m_gameTex; }
    // Each frame before drawing: the targets are rebuilt when they resize.
    void updateViewTextures(const IRenderer& renderer);

    // The main window's finished frame, over its backbuffer, on a clear of
    // libgui's background colour. Call after libgui_end_frame.
    void drawMain(LibguiUi* ui, uint16_t fbWidth, uint16_t fbHeight);

    // A tool window's target: a slot, 0 when every view is taken. Drawn the
    // same way, into `nativeWindow`'s swapchain, rebuilt when its size
    // changes. Remove it before the OS window goes, and keep the window a
    // few frames more: the GPU may still be presenting to it.
    uint32_t addWindow();
    void drawWindow(uint32_t slot, LibguiUi* ui, void* nativeWindow, uint16_t fbWidth, uint16_t fbHeight);
    void removeWindow(uint32_t slot);

private:
    struct Impl;
    std::unique_ptr<Impl> m;
    uint64_t m_sceneTex = 0, m_gameTex = 0;
};
