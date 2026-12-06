// EditorUiDraw (ui_draw.h): the libgui editor's only bgfx.
#include "editor/libgui/ui_draw.h"

#include "render/gpu_bgfx.h"
#include "render/renderer_interface.h"
#include "render/ui/libgui_bgfx.h"

#include <bgfx/bgfx.h>

#include <algorithm>
#include <map>

namespace {
constexpr bgfx::ViewId kMainView = 200;
constexpr uint32_t kMaxWindows = 48;   // views 201..248

uint32_t clearColour(LibguiUi* ui) {
    LibguiColor c{};
    libgui_frame_clear_color(ui, &c);
    const auto u8 = [](float v) { return (uint32_t)std::clamp(v * 255.0f + 0.5f, 0.0f, 255.0f); };
    return (u8(c.r) << 24) | (u8(c.g) << 16) | (u8(c.b) << 8) | 0xFF;
}
}  // namespace

struct EditorUiDraw::Impl {
    struct Window {
        bgfx::FrameBufferHandle fb = BGFX_INVALID_HANDLE;
        uint16_t w = 0, h = 0;
    };
    LibguiBgfx backend;
    bool ready = false;
    std::map<uint32_t, Window> windows;   // by slot; view = kMainView + slot
};

EditorUiDraw::EditorUiDraw() : m(std::make_unique<Impl>()) {}
EditorUiDraw::~EditorUiDraw() { shutdown(); }

bool EditorUiDraw::init(std::string& error) {
    if (!m->backend.init(error)) return false;
    m->ready = true;
    m_sceneTex = m->backend.registerTexture(BGFX_INVALID_HANDLE);
    m_gameTex = m->backend.registerTexture(BGFX_INVALID_HANDLE);
    return true;
}

void EditorUiDraw::shutdown() {
    if (!m || !m->ready) return;
    while (!m->windows.empty()) removeWindow(m->windows.begin()->first);
    m->backend.shutdown();
    m->ready = false;
}

void EditorUiDraw::prepareUi(LibguiUi* ui) { m->backend.prepareUi(ui); }
void EditorUiDraw::releaseUi(LibguiUi* ui) { if (m->ready) m->backend.releaseUi(ui); }

void EditorUiDraw::updateViewTextures(const IRenderer& renderer) {
    m->backend.setTexture(m_sceneTex, gpu::toBgfx(renderer.sceneColorTexture()));
    m->backend.setTexture(m_gameTex, gpu::toBgfx(renderer.gameColorTex()));
}

void EditorUiDraw::drawMain(LibguiUi* ui, uint16_t fbWidth, uint16_t fbHeight) {
    bgfx::setViewClear(kMainView, BGFX_CLEAR_COLOR, clearColour(ui));
    m->backend.render(ui, kMainView, fbWidth, fbHeight, LibguiBgfx::Output::Screen);
}

uint32_t EditorUiDraw::addWindow() {
    for (uint32_t slot = 1; slot <= kMaxWindows; ++slot)
        if (!m->windows.count(slot)) {
            m->windows[slot] = {};
            return slot;
        }
    return 0;
}

void EditorUiDraw::drawWindow(uint32_t slot, LibguiUi* ui, void* nativeWindow, uint16_t fbWidth, uint16_t fbHeight) {
    const auto it = m->windows.find(slot);
    if (it == m->windows.end() || !nativeWindow || !fbWidth || !fbHeight) return;
    Impl::Window& w = it->second;
    if (!bgfx::isValid(w.fb) || w.w != fbWidth || w.h != fbHeight) {
        if (bgfx::isValid(w.fb)) bgfx::destroy(w.fb);
        bgfx::SwapChain sc;   // formats left to the backend
        sc.nwh = nativeWindow;
        sc.width = fbWidth;
        sc.height = fbHeight;
        w.fb = bgfx::createFrameBuffer(sc);
        w.w = fbWidth;
        w.h = fbHeight;
    }
    const bgfx::ViewId view = (bgfx::ViewId)(kMainView + slot);
    bgfx::setViewFrameBuffer(view, w.fb);
    bgfx::setViewClear(view, BGFX_CLEAR_COLOR, clearColour(ui));
    m->backend.render(ui, view, fbWidth, fbHeight, LibguiBgfx::Output::Screen);
}

void EditorUiDraw::removeWindow(uint32_t slot) {
    const auto it = m->windows.find(slot);
    if (it == m->windows.end()) return;
    const bgfx::ViewId view = (bgfx::ViewId)(kMainView + slot);
    // The view keeps its settings: left pointing at a destroyed framebuffer
    // with a clear, it would clear whatever reuses the handle.
    bgfx::setViewClear(view, BGFX_CLEAR_NONE);
    bgfx::setViewFrameBuffer(view, BGFX_INVALID_HANDLE);
    if (bgfx::isValid(it->second.fb)) bgfx::destroy(it->second.fb);
    m->windows.erase(it);
}
