// The renderer's UI part: a libgui Ui's finished frame over the backbuffer
// (WO-067, docs/contracts/game-ui.md). One concern per TU (src/render/info.md).
//
// libgui's renderer (render/ui/libgui_bgfx.h) is made on the first prepareUi,
// so a game that never shows UI compiles no UI program and uploads no atlas.
// Built without game UI (ENGINE_WITH_GAME_UI unset), every call answers "no
// UI here" and the file names no libgui at all.
#include "render/renderer.h"

#if ENGINE_WITH_GAME_UI
#include "core/logger.h"
#include "render/ui/libgui_bgfx.h"

#include <bgfx/bgfx.h>

#include <string>

bool Renderer::prepareUi(LibguiUi* ui) {
    if (!ui || !m_initialized || m_offscreen) return false;   // offscreen: no backbuffer
    if (!m_ui) {
        if (m_uiRefused) return false;
        auto* r = new LibguiBgfx();
        std::string error;
        if (!r->init(error)) {
            // A libgui whose render contract or vertex layout the shaders were
            // not ported for: drawn nearly right is worse than not drawn.
            LOG_ERROR("Renderer", "game UI is not drawn: %s", error.c_str());
            r->shutdown();
            delete r;
            m_uiRefused = true;
            return false;
        }
        m_ui = r;
    }
    m_ui->prepareUi(ui);
    return true;
}

void Renderer::releaseUi(LibguiUi* ui) {
    if (m_uiFrame == ui) m_uiFrame = nullptr;
    if (m_ui && ui) m_ui->releaseUi(ui);
}

void Renderer::drawUi() {
    LibguiUi* ui = m_uiFrame;
    m_uiFrame = nullptr;   // drawn once; the next frame submits again
    if (!ui || !m_ui || !m_initialized || m_offscreen) return;
    bgfx::setViewFrameBuffer(kUiView, BGFX_INVALID_HANDLE);
    // Over a world view the UI blends onto it. Alone (a title screen, a game
    // with no camera yet) it clears first, or it would draw over the last
    // picture the swap chain held.
    if (m_viewRendered) bgfx::setViewClear(kUiView, BGFX_CLEAR_NONE);
    else                bgfx::setViewClear(kUiView, BGFX_CLEAR_COLOR, 0x000000ff);
    if (m_ui->render(ui, kUiView, (uint16_t)m_backW, (uint16_t)m_backH))
        m_viewRendered = true;   // the back buffer holds a picture: not blanked
}

void Renderer::shutdownUi() {
    m_uiFrame = nullptr;
    if (!m_ui) return;
    m_ui->shutdown();   // every Ui's atlas textures, the program, the uniforms
    delete m_ui;
    m_ui = nullptr;
}

#else   // built without game UI: no UI is drawn, and prepareUi says so

bool Renderer::prepareUi(LibguiUi*) { return false; }
void Renderer::releaseUi(LibguiUi*) {}
void Renderer::drawUi() { m_uiFrame = nullptr; }
void Renderer::shutdownUi() {}

#endif
