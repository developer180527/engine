#pragma once
// ── EditorViews — the Scene and Game Views as the renderer's surfaces ───────
// Two EDITOR_VIEWPORT surfaces of the renderer behind the contract (WO-099,
// contract 7), each shown in its panel as a UI image (surfaceImage). Each
// frame the Scene View is the editor camera's view of the world the renderer
// reads (the edited one, or Play's), and the Game View the primary camera's,
// with its grade: both handed to the runtime as the frame's views.
//
// The scene surface follows its panel, supersampled by one factor (at most
// 2x) and made again only once the size has held for 5 frames and differs by
// more than 8 px, as the session sizes the ImGui editor's target. The game
// surface is the game's screen (game_screen.h), set by the editor.
#include "core/colour.h"
#include "core/logger.h"
#include "render/display_settings.h"
#include "render/view_math.h"
#include "runtime/renderer_driver.h"
#include "runtime/runtime.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <string>

namespace edlg {

class EditorViews {
public:
    explicit EditorViews(EngineRuntime& rt) : m_rt(rt) {}
    ~EditorViews() { shutdown(); }
    EditorViews(const EditorViews&) = delete;
    EditorViews& operator=(const EditorViews&) = delete;

    // False with why: no renderer, or one with no editor viewports or UI.
    bool init(std::string& why) {
        RendererDriver* d = m_rt.rendererDriver();
        if (!d || !d->live()) { why = "no renderer is attached"; return false; }
        const EngRendererCaps caps = d->provider()->caps;
        if (!(caps & ENG_RENDERER_CAP_EDITOR) || !(caps & ENG_RENDERER_CAP_UI)) {
            why = std::string("the renderer '") + d->provider()->name +
                  "' has no editor viewports or draws no UI (CAP_EDITOR, CAP_UI)";
            return false;
        }
        m_scene = d->createEditorViewport(m_sceneW, m_sceneH, why);
        m_game = m_scene ? d->createEditorViewport(m_gameW, m_gameH, why) : 0;
        if (!m_game) { shutdown(); return false; }
        m_sceneImage = d->surfaceImage(m_scene);
        m_gameImage = d->surfaceImage(m_game);
        m_rt.setGameUiSurface(m_game);   // a game's UI over the Game View, as the player sees it
        return true;
    }
    void shutdown() {
        RendererDriver* d = m_rt.rendererDriver();
        if (d && (m_scene || m_game)) m_rt.setGameUiSurface(0);
        if (d && m_scene) d->destroySurface(m_scene);
        if (d && m_game) d->destroySurface(m_game);
        m_scene = m_game = 0;
        m_sceneImage = m_gameImage = 0;
    }

    // The ids libgui shows the views by (libgui_viewport).
    uint32_t sceneSurface() const { return m_scene; }
    uint32_t gameSurface() const { return m_game; }
    uint64_t sceneImage() const { return m_sceneImage; }
    uint64_t gameImage() const { return m_gameImage; }
    uint32_t sceneW() const { return m_sceneW; }
    uint32_t sceneH() const { return m_sceneH; }
    uint32_t gameW() const { return m_gameW; }
    uint32_t gameH() const { return m_gameH; }

    // The Scene View's panel, in its own points, as laid out this frame.
    void setSceneViewSize(int w, int h) {
        m_desiredW = std::max(w, 64);
        m_desiredH = std::max(h, 64);
    }
    // The game's screen in pixels (game_screen.h's target).
    void setGameSize(int w, int h) {
        if (w <= 0 || h <= 0 || (uint32_t(w) == m_gameW && uint32_t(h) == m_gameH)) return;
        if (resize(m_game, uint32_t(w), uint32_t(h))) { m_gameW = uint32_t(w); m_gameH = uint32_t(h); }
    }

    // The editor camera's projection for the Scene View, the renderer's own
    // built the same way from the lens (the gizmo reads it: x and y agree in
    // either depth convention).
    void sceneProjection(float fovDegrees, float proj[16]) const {
        viewmath::perspective(proj, fovDegrees, float(m_sceneW) / float(m_sceneH), kNear, kFar, false);
    }

    // This frame's views, to the runtime: the Scene View from `view` (the
    // editor camera), the Game View from the primary camera when there is
    // one (false: none). Call once a frame, before the frame ends.
    bool submit(const float view[16], float fovDegrees) {
        resizeScene();
        EngRenderView v[2] = {};
        EngRenderView& s = v[0];
        s.surface = m_scene;
        s.flags = ENG_VIEW_F_CLEAR;
        std::copy(view, view + 16, s.view);
        s.projection = ENG_PROJECTION_PERSPECTIVE;
        s.fov_y_degrees = fovDegrees;
        s.near_plane = kNear;
        s.far_plane = kFar;
        // The editor's grey, an sRGB colour, as the scene target cleared to.
        const float grey = colour::srgbToLinear(0.102f);
        s.clear_color[0] = s.clear_color[1] = s.clear_color[2] = grey;
        s.clear_color[3] = 1.0f;
        const DisplayTransform defaults;   // the Scene View keeps the defaults
        s.exposure = defaults.exposure;
        s.tone_mapper = defaults.toneMapper == display::ToneMapper::None ? ENG_TONE_MAPPER_NONE
                                                                         : ENG_TONE_MAPPER_PBR_NEUTRAL;
        const bool game = m_rt.primaryView(m_game, v[1]);
        m_rt.setHostViews(v, game ? 2u : 1u);
        return game;
    }

private:
    static constexpr float kNear = 0.1f, kFar = 1000.0f;

    bool resize(uint32_t surface, uint32_t w, uint32_t h) {
        RendererDriver* d = m_rt.rendererDriver();
        if (!d || !surface) return false;
        if (d->resize(surface, w, h) == ENG_OK) return true;
        LOG_WARN("Editor", "a view's surface stays its size: %ux%u refused", w, h);
        return false;
    }
    void resizeScene() {
        const float ssaa = std::min(2.0f, std::max(1.0f, std::min((float)m_rt.width() / (float)m_desiredW,
                                                                  (float)m_rt.height() / (float)m_desiredH)));
        const int w = int(float(m_desiredW) * ssaa), h = int(float(m_desiredH) * ssaa);
        if (m_desiredW == m_lastW && m_desiredH == m_lastH) {
            if (m_stable < 1000) ++m_stable;
        } else {
            m_stable = 0;
            m_lastW = m_desiredW;
            m_lastH = m_desiredH;
        }
        if ((std::abs(w - int(m_sceneW)) > 8 || std::abs(h - int(m_sceneH)) > 8) && m_stable >= 5 &&
            resize(m_scene, uint32_t(w), uint32_t(h))) {
            m_sceneW = uint32_t(w);
            m_sceneH = uint32_t(h);
        }
    }

    EngineRuntime& m_rt;
    uint32_t m_scene = 0, m_game = 0;
    uint64_t m_sceneImage = 0, m_gameImage = 0;
    uint32_t m_sceneW = 1280, m_sceneH = 720, m_gameW = 1280, m_gameH = 720;
    int m_desiredW = 1280, m_desiredH = 720, m_lastW = 0, m_lastH = 0, m_stable = 0;
};

}  // namespace edlg
