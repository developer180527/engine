// EditorUiDraw (ui_draw.h): the libgui editor's only bgfx.
#include "editor/libgui/ui_draw.h"

#include "render/gpu_bgfx.h"
#include "render/renderer_interface.h"
#include "render/ui/libgui_bgfx.h"

#include <bgfx/bgfx.h>

#include <algorithm>

namespace {
constexpr bgfx::ViewId kMainView = 200;
}

struct EditorUiDraw::Impl {
    LibguiBgfx backend;
    bool ready = false;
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
    LibguiColor c{};
    libgui_frame_clear_color(ui, &c);
    const auto u8 = [](float v) { return (uint32_t)std::clamp(v * 255.0f + 0.5f, 0.0f, 255.0f); };
    bgfx::setViewClear(kMainView, BGFX_CLEAR_COLOR, (u8(c.r) << 24) | (u8(c.g) << 16) | (u8(c.b) << 8) | 0xFF);
    m->backend.render(ui, kMainView, fbWidth, fbHeight, LibguiBgfx::Output::Screen);
}
