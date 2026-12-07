#pragma once
// ── The game's screen in the editor's Game View ──────────────────────────────
// The Game View is the game's window, as the project describes it (project.json
// "window", ProjectContext::Window): a fullscreen game's screen is the monitor
// it fills, so the view shows the monitor's shape, letterboxed and scaled into
// the panel; a fixed-size window shows its size, at most 1:1; a resizable one
// fills the panel, as a window dragged to that size would. The game's UI gets
// the screen's logical size (what it would see in its own window), and the
// target is made at the pixels the panel shows it at, so nothing is scaled
// twice.
#include "project/project_context.h"

#include <algorithm>
#include <cmath>

struct GameScreenFit {
    float boxW = 0.0f, boxH = 0.0f;         // the picture in the panel, in points
    float screenW = 0.0f, screenH = 0.0f;   // the game's screen, in its logical units
    int   targetW = 0, targetH = 0;         // the Game View's target, in pixels
    float uiScale = 1.0f;                   // target pixels per screen unit
    bool  valid() const { return targetW > 0 && targetH > 0; }
};

// monitorW x monitorH: the monitor a fullscreen game fills, in the units the
// window reports its size in (points on macOS). panelW x panelH: the space the
// Game View has, in points; panelScale its pixels per point.
inline GameScreenFit fitGameScreen(const ProjectContext::Window& win, float monitorW, float monitorH,
                                   float panelW, float panelH, float panelScale) {
    GameScreenFit f;
    if (!(panelW >= 1.0f) || !(panelH >= 1.0f)) return f;
    if (!(panelScale > 0.0f)) panelScale = 1.0f;
    float sw = panelW, sh = panelH;   // resizable: the window is the panel
    float most = 1e30f;               // how far the screen may be scaled up into the panel
    if (win.fullscreen() && monitorW >= 1.0f && monitorH >= 1.0f) {
        sw = monitorW; sh = monitorH;
    } else if (!win.resizable && win.width && win.height) {
        sw = (float)win.width; sh = (float)win.height;
        most = 1.0f;                  // a fixed window is never larger than it is
    }
    const float fit = std::min({panelW / sw, panelH / sh, most});
    f.screenW = sw;
    f.screenH = sh;
    f.targetW = std::max(1, (int)std::lround(sw * fit * panelScale));
    f.targetH = std::max(1, (int)std::lround(sh * fit * panelScale));
    // The box on the pixel grid, so the target maps 1:1 onto what is shown.
    f.boxW = (float)f.targetW / panelScale;
    f.boxH = (float)f.targetH / panelScale;
    f.uiScale = (float)f.targetW / sw;
    return f;
}

// A window point inside the box (bx, by: its top-left; boxW x boxH its size)
// as a point on the game's screen. False outside it.
inline bool toGameScreen(const GameScreenFit& f, float bx, float by, float x, float y, float& gx, float& gy) {
    if (!f.valid() || f.boxW <= 0.0f || f.boxH <= 0.0f) return false;
    gx = (x - bx) * f.screenW / f.boxW;
    gy = (y - by) * f.screenH / f.boxH;
    return x >= bx && y >= by && x < bx + f.boxW && y < by + f.boxH;
}
