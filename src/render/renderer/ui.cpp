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
#include "render/gpu_bgfx.h"
#include "render/material.h"
#include "render/material_registry.h"
#include "render/texture.h"
#include "render/texture_registry.h"
#include "render/ui/libgui_bgfx.h"

#include <bgfx/bgfx.h>

#include <algorithm>
#include <cmath>
#include <string>

bool Renderer::prepareUi(LibguiUi* ui) {
    // No backbuffer to draw over offscreen, unless the screen is the Game
    // View (setScreenUiOnGameView); a panel needs none (prepareUiPanel).
    if (m_offscreen && !m_screenUiOnGameView) return false;
    return prepareUiRenderer(ui);
}

bool Renderer::prepareUiRenderer(LibguiUi* ui) {
    if (!ui || !makeUiRenderer()) return false;
    m_ui->prepareUi(ui);
    return true;
}

bool Renderer::makeUiRenderer() {
    if (!m_initialized) return false;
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
    return true;
}

uint64_t Renderer::createUiImage(uint16_t width, uint16_t height, const void* rgba) {
    if (!width || !height || !rgba || !makeUiRenderer()) return 0;
    if (m_uiImages.size() >= kMaxUiImages) {
        LOG_ERROR("Renderer", "a UI image is refused: %zu are live, the most this renderer holds", kMaxUiImages);
        return 0;
    }
    const uint32_t caps = bgfx::getCaps()->limits.maxTextureSize;
    if (width > caps || height > caps) {
        LOG_ERROR("Renderer", "a UI image is refused: %ux%u is past this GPU's %u a side", width, height, caps);
        return 0;
    }
    const uint64_t flags = BGFX_SAMPLER_U_CLAMP | BGFX_SAMPLER_V_CLAMP;   // libgui's contract: bilinear, clamped
    bgfx::TextureHandle tex = bgfx::createTexture2D(width, height, false, 1, bgfx::TextureFormat::RGBA8, flags,
                                                    bgfx::copy(rgba, (uint32_t)width * height * 4));
    if (!bgfx::isValid(tex)) {
        LOG_ERROR("Renderer", "a UI image is refused: no %ux%u texture", width, height);
        return 0;
    }
    const uint64_t id = m_ui->registerTexture(tex);
    m_uiImages[id] = gpu::fromBgfx(tex);
    return id;
}

void Renderer::destroyUiImage(uint64_t image) {
    auto it = m_uiImages.find(image);
    if (it == m_uiImages.end()) return;
    if (m_ui) m_ui->releaseTexture(image);
    bgfx::destroy(gpu::toBgfx(it->second));   // bgfx frees it after the frame that may still draw it
    m_uiImages.erase(it);
}

Renderer::UiPanel* Renderer::uiPanel(LibguiUi* ui) {
    for (UiPanel& p : m_uiPanels)
        if (p.ui == ui) return &p;
    return nullptr;
}

uint32_t Renderer::prepareUiPanel(LibguiUi* ui, uint16_t width, uint16_t height) {
    if (!ui || !width || !height || !m_textures || !m_materials) return 0;
    if (UiPanel* p = uiPanel(ui)) return p->material.id;   // prepared already
    if (m_uiPanels.size() >= kMaxUiPanels) {
        LOG_ERROR("Renderer", "a UI panel is refused: %u are live, the most this renderer draws",
                  kMaxUiPanels);
        return 0;
    }
    // The texture is sRGB because the scene samples base colour as sRGB; the
    // libgui shader writes linear colour into it (LibguiBgfx::Output).
    const uint64_t flags = BGFX_TEXTURE_RT | BGFX_TEXTURE_SRGB | BGFX_SAMPLER_U_CLAMP | BGFX_SAMPLER_V_CLAMP;
    if (!bgfx::isTextureValid(0, false, 1, bgfx::TextureFormat::RGBA8, flags)) {
        LOG_ERROR("Renderer", "a UI panel is refused: this GPU cannot render into an sRGB RGBA8 texture");
        return 0;
    }
    if (!prepareUiRenderer(ui)) return 0;   // libgui's renderer, and this Ui's atlas
    bgfx::TextureHandle tex = bgfx::createTexture2D(width, height, false, 1, bgfx::TextureFormat::RGBA8, flags);
    if (!bgfx::isValid(tex)) {
        LOG_ERROR("Renderer", "a UI panel is refused: no %ux%u render texture", width, height);
        m_ui->releaseUi(ui);
        return 0;
    }
    bgfx::FrameBufferHandle fb = bgfx::createFrameBuffer(1, &tex, false);   // the registry owns tex
    UiPanel p;
    p.ui = ui;
    p.fb = gpu::fromBgfx(fb);
    p.width = width;
    p.height = height;
    p.texture = m_textures->addTexture(Texture(gpu::fromBgfx(tex), width, height));
    const float white[4] = { 1.0f, 1.0f, 1.0f, 1.0f };
    // Fully rough and not metal: a screen in the world, lit like the surfaces
    // around it, with no highlight across its text.
    p.material = m_materials->addMaterial(Material::standard(white, 1.0f, 0.0f, p.texture), "a UI panel");
    if (!bgfx::isValid(fb) || !p.material.valid()) {
        LOG_ERROR("Renderer", "a UI panel is refused: its target or material could not be made");
        if (bgfx::isValid(fb)) bgfx::destroy(fb);
        m_textures->removeTexture(p.texture);
        m_ui->releaseUi(ui);
        return 0;
    }
    for (uint32_t slot = 0; slot < kMaxUiPanels; ++slot) {
        const bool taken = std::any_of(m_uiPanels.begin(), m_uiPanels.end(),
                                       [&](const UiPanel& q) { return q.slot == slot; });
        if (!taken) { p.slot = slot; break; }
    }
    m_uiPanels.push_back(p);
    return p.material.id;
}

void Renderer::submitUi(LibguiUi* ui) {
    if (UiPanel* p = uiPanel(ui)) p->pending = true;   // drawn into its texture at frame()
    else m_uiFrame = ui;
}

void Renderer::releaseUi(LibguiUi* ui) {
    if (m_uiFrame == ui) m_uiFrame = nullptr;
    for (auto it = m_uiPanels.begin(); it != m_uiPanels.end(); ++it) {
        if (it->ui != ui) continue;
        bgfx::FrameBufferHandle fb = gpu::toBgfx(it->fb);
        if (bgfx::isValid(fb)) bgfx::destroy(fb);
        if (m_materials) m_materials->removeMaterial(it->material);
        if (m_textures) m_textures->removeTexture(it->texture);   // destroys the GPU texture
        m_uiPanels.erase(it);
        break;
    }
    if (m_ui && ui) m_ui->releaseUi(ui);
}

namespace {
// The sRGB decode, for a clear colour going into an sRGB target as linear.
float srgbToLinear(float c) {
    return c <= 0.04045f ? c / 12.92f : std::pow((c + 0.055f) / 1.055f, 2.4f);
}
uint32_t packRgba(float r, float g, float b, float a) {
    auto u8 = [](float v) { return (uint32_t)std::lround(std::clamp(v, 0.0f, 1.0f) * 255.0f); };
    return (u8(r) << 24) | (u8(g) << 16) | (u8(b) << 8) | u8(a);
}
}  // namespace

void Renderer::drawUi() {
    // Panels first, each into its texture: only those built since they were
    // last drawn. The scene sampled them earlier this frame, so it shows the
    // new picture next frame.
    if (m_ui && m_initialized) {
        for (UiPanel& p : m_uiPanels) {
            if (!p.pending) continue;
            p.pending = false;
            const bgfx::ViewId view = (bgfx::ViewId)(kUiView + 1 + p.slot);
            bgfx::setViewFrameBuffer(view, gpu::toBgfx(p.fb));
            // The panel's background is libgui's clear colour, opaque: a
            // surface in the world, not a window onto what is behind it.
            LibguiColor c{};
            libgui_frame_clear_color(p.ui, &c);
            bgfx::setViewClear(view, BGFX_CLEAR_COLOR,
                               packRgba(srgbToLinear(c.r), srgbToLinear(c.g), srgbToLinear(c.b), 1.0f));
            m_ui->render(p.ui, view, p.width, p.height, LibguiBgfx::Output::SrgbTexture);
        }
    }
    LibguiUi* ui = m_uiFrame;
    m_uiFrame = nullptr;   // drawn once; the next frame submits again
    if (!ui || !m_ui || !m_initialized) return;
    if (m_screenUiOnGameView) {
        // The editor's Play: the game's screen is the Game View, so its UI
        // goes over that view's display target, after the output pass wrote
        // it (kUiView follows kGameOutputView). Without this frame's picture
        // underneath it clears, as the screen does below.
        if (!ensureGameFB()) return;
        bgfx::setViewFrameBuffer(kUiView, gpu::toBgfx(m_gameFB));
        if (m_drawnThisFrame[(size_t)DisplayView::Game]) bgfx::setViewClear(kUiView, BGFX_CLEAR_NONE);
        else bgfx::setViewClear(kUiView, BGFX_CLEAR_COLOR, 0x000000ff);
        m_ui->render(ui, kUiView, (uint16_t)m_gameFbW, (uint16_t)m_gameFbH, LibguiBgfx::Output::Screen);
        return;
    }
    if (m_offscreen) return;
    bgfx::setViewFrameBuffer(kUiView, BGFX_INVALID_HANDLE);
    // Over a world view the UI blends onto it. Alone (a title screen, a game
    // with no camera yet) it clears first, or it would draw over the last
    // picture the swap chain held.
    if (m_viewRendered) bgfx::setViewClear(kUiView, BGFX_CLEAR_NONE);
    else                bgfx::setViewClear(kUiView, BGFX_CLEAR_COLOR, 0x000000ff);
    // An HDR back buffer holds linear colour (1.0 SDR white): the UI's shader
    // writes linear there, as forward-bgfx's HDR window does.
    if (m_ui->render(ui, kUiView, (uint16_t)m_backW, (uint16_t)m_backH,
                     m_hdrBackbuffer ? LibguiBgfx::Output::SrgbTexture : LibguiBgfx::Output::Screen))
        m_viewRendered = true;   // the back buffer holds a picture: not blanked
}

void Renderer::shutdownUi() {
    m_uiFrame = nullptr;
    // A panel still live here outlived its owner's releaseUi: its target goes
    // with the device; its texture and material went with their registries.
    for (UiPanel& p : m_uiPanels) {
        bgfx::FrameBufferHandle fb = gpu::toBgfx(p.fb);
        if (bgfx::isValid(fb)) bgfx::destroy(fb);
    }
    m_uiPanels.clear();
    for (auto& [id, tex] : m_uiImages) bgfx::destroy(gpu::toBgfx(tex));   // the game's images it never freed
    m_uiImages.clear();
    if (!m_ui) return;
    m_ui->shutdown();   // every Ui's atlas textures, the program, the uniforms
    delete m_ui;
    m_ui = nullptr;
}

#else   // built without game UI: no UI is drawn, and prepareUi says so

bool Renderer::prepareUi(LibguiUi*) { return false; }
bool Renderer::prepareUiRenderer(LibguiUi*) { return false; }
bool Renderer::makeUiRenderer() { return false; }
uint64_t Renderer::createUiImage(uint16_t, uint16_t, const void*) { return 0; }
void Renderer::destroyUiImage(uint64_t) {}
uint32_t Renderer::prepareUiPanel(LibguiUi*, uint16_t, uint16_t) { return 0; }
Renderer::UiPanel* Renderer::uiPanel(LibguiUi*) { return nullptr; }
void Renderer::submitUi(LibguiUi* ui) { m_uiFrame = ui; }
void Renderer::releaseUi(LibguiUi*) {}
void Renderer::drawUi() { m_uiFrame = nullptr; }
void Renderer::shutdownUi() {}

#endif
