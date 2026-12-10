// EditorUiDraw (ui_draw.h): the libgui editor's windows, to the renderer.
#include "editor/libgui/ui_draw.h"

#include "core/logger.h"
#include "runtime/renderer_driver.h"
#include "runtime/runtime.h"

EditorUiDraw::~EditorUiDraw() { shutdown(); }

RendererDriver* EditorUiDraw::driver() const { return m_rt ? m_rt->rendererDriver() : nullptr; }

bool EditorUiDraw::init(EngineRuntime& rt, std::string& error) {
    RendererDriver* d = rt.rendererDriver();
    if (!d || !d->live() || !rt.windowSurface()) {
        error = "no renderer is drawing the window";
        return false;
    }
    if (!(d->provider()->caps & ENG_RENDERER_CAP_UI)) {
        error = std::string("the renderer '") + d->provider()->name + "' draws no UI";
        return false;
    }
    m_rt = &rt;
    return true;
}

void EditorUiDraw::shutdown() {
    while (!m_windows.empty()) removeWindow(m_windows.begin()->first);
    m_rt = nullptr;
}

void EditorUiDraw::prepareUi(LibguiUi* ui) { RendererDriver::prepareUi(ui); }

void EditorUiDraw::releaseUi(LibguiUi* ui) {
    if (RendererDriver* d = driver()) d->forgetUi(ui);
}

void EditorUiDraw::drawMain(LibguiUi* ui) {
    if (RendererDriver* d = driver()) d->submitUi(ui, m_rt->windowSurface(), /*ownBackground=*/true);
}

uint32_t EditorUiDraw::addWindow() {
    for (uint32_t slot = 1; slot <= kMaxWindows; ++slot)
        if (!m_windows.count(slot)) {
            m_windows[slot] = {};
            return slot;
        }
    return 0;
}

void EditorUiDraw::drawWindow(uint32_t slot, LibguiUi* ui, void* nativeWindow, void* nativeDisplay, uint32_t fbWidth,
                              uint32_t fbHeight) {
    const auto it = m_windows.find(slot);
    RendererDriver* d = driver();
    if (it == m_windows.end() || !d || !nativeWindow || !fbWidth || !fbHeight) return;
    Window& w = it->second;
    if (!w.surface) {
        std::string why;
        w.surface = d->createWindow(nativeWindow, nativeDisplay, fbWidth, fbHeight, why);
        if (!w.surface) {
            LOG_ERROR("Editor", "a tool window's surface: %s", why.c_str());
            return;
        }
        w.w = fbWidth;
        w.h = fbHeight;
    } else if (w.w != fbWidth || w.h != fbHeight) {
        if (d->resize(w.surface, fbWidth, fbHeight) == ENG_OK) {
            w.w = fbWidth;
            w.h = fbHeight;
        }
    }
    d->submitUi(ui, w.surface, /*ownBackground=*/true);
}

void EditorUiDraw::removeWindow(uint32_t slot) {
    const auto it = m_windows.find(slot);
    if (it == m_windows.end()) return;
    if (RendererDriver* d = driver(); d && it->second.surface) d->destroySurface(it->second.surface);
    m_windows.erase(it);
}
