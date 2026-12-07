// ── title_bar_linux_sdl3 — the editor's own title strip on Linux (SDL3) ─────
// See title_bar.h. Linux has no portable "hide the bar, keep the window" call
// (decorations are the compositor's), so this does what Chrome does there:
// the window draws its own decorations (client-side), and SDL's hit test tells
// the window manager which points are the title bar and which are the resize
// edges. The WM still runs every move and resize itself (snapping, tiling,
// the animations), on X11 (_NET_WM_MOVERESIZE) and Wayland (xdg_toplevel
// move / resize) alike, so none of what title_bar.h warns about is lost.
//
// UNVERIFIED: written on macOS, with no Linux desktop to run it on. Known gap:
// a double-click on the strip does not maximise, because the WM takes the
// press (the maximise button does).
#include "runtime/platform/title_bar.h"

#include <SDL3/SDL.h>

#include <cstdint>
#include <unordered_map>
#include <vector>

namespace platwin {

namespace {

constexpr float kBarHeight = 32.0f;   // Chrome's and Windows 11's caption height
constexpr int   kEdge      = 6;       // the resize border, in points

struct Hidden {
    std::vector<SDL_FRect> drag;   // the strip's empty stretches
};
std::unordered_map<SDL_Window*, Hidden> g_hidden;
std::unordered_map<void*, SDL_Window*> g_byNative;   // windows whose bar is hidden

// The handle Sdl3Platform::nativeWindowHandle gives: a Wayland surface, or
// an X11 window id cast to a pointer.
SDL_Window* windowOf(void* native) {
    if (!native) return nullptr;
    if (const auto it = g_byNative.find(native); it != g_byNative.end()) return it->second;
    int n = 0;
    SDL_Window** all = SDL_GetWindows(&n);
    SDL_Window* found = nullptr;
    for (int i = 0; all && i < n && !found; ++i) {
        const SDL_PropertiesID props = SDL_GetWindowProperties(all[i]);
        void* surf = SDL_GetPointerProperty(props, SDL_PROP_WINDOW_WAYLAND_SURFACE_POINTER, nullptr);
        void* x11 = (void*)(uintptr_t)SDL_GetNumberProperty(props, SDL_PROP_WINDOW_X11_WINDOW_NUMBER, 0);
        if ((surf && surf == native) || (x11 && x11 == native)) found = all[i];
    }
    SDL_free(all);
    return found;
}

SDL_HitTestResult SDLCALL hitTest(SDL_Window* win, const SDL_Point* pt, void*) {
    int w = 0, h = 0;
    SDL_GetWindowSize(win, &w, &h);
    // A maximised window has no edges to resize from.
    if (!(SDL_GetWindowFlags(win) & SDL_WINDOW_MAXIMIZED)) {
        const bool l = pt->x < kEdge, r = pt->x >= w - kEdge, t = pt->y < kEdge, b = pt->y >= h - kEdge;
        if (t && l) return SDL_HITTEST_RESIZE_TOPLEFT;
        if (t && r) return SDL_HITTEST_RESIZE_TOPRIGHT;
        if (b && l) return SDL_HITTEST_RESIZE_BOTTOMLEFT;
        if (b && r) return SDL_HITTEST_RESIZE_BOTTOMRIGHT;
        if (t) return SDL_HITTEST_RESIZE_TOP;
        if (b) return SDL_HITTEST_RESIZE_BOTTOM;
        if (l) return SDL_HITTEST_RESIZE_LEFT;
        if (r) return SDL_HITTEST_RESIZE_RIGHT;
    }
    const auto it = g_hidden.find(win);
    if (it != g_hidden.end())
        for (const SDL_FRect& d : it->second.drag)
            if (pt->x >= d.x && pt->x < d.x + d.w && pt->y >= d.y && pt->y < d.y + d.h) return SDL_HITTEST_DRAGGABLE;
    return SDL_HITTEST_NORMAL;
}

bool hidden(void* native) { return g_hidden.count(windowOf(native)) != 0; }

}  // namespace

bool hideTitleBar(void* nativeWindow) {
    SDL_Window* w = windowOf(nativeWindow);
    if (!w) return false;
    if (!SDL_SetWindowBordered(w, false)) return false;
    if (!SDL_SetWindowHitTest(w, hitTest, nullptr)) {
        SDL_SetWindowBordered(w, true);   // no hit test: no way to move it; keep the WM's bar
        return false;
    }
    g_hidden[w] = {};
    g_byNative[nativeWindow] = w;
    return true;
}

float titleBarInset(void*) { return 0.0f; }   // the buttons are drawn at the trailing edge
float titleBarHeight(void* nativeWindow) { return hidden(nativeWindow) ? kBarHeight : 0.0f; }

// The WM takes the press through the hit test; nothing to start from here.
bool beginWindowDrag(void*) { return false; }

bool toggleWindowZoom(void* nativeWindow) {
    SDL_Window* w = windowOf(nativeWindow);
    if (!w) return false;
    return (SDL_GetWindowFlags(w) & SDL_WINDOW_MAXIMIZED) ? SDL_RestoreWindow(w) : SDL_MaximizeWindow(w);
}

bool titleBarNeedsCustomButtons() { return !g_hidden.empty(); }

bool minimizeWindow(void* nativeWindow) {
    SDL_Window* w = windowOf(nativeWindow);
    return w && SDL_MinimizeWindow(w);
}

bool isWindowZoomed(void* nativeWindow) {
    SDL_Window* w = windowOf(nativeWindow);
    return w && (SDL_GetWindowFlags(w) & SDL_WINDOW_MAXIMIZED);
}

void setTitleBarDragRegions(void* nativeWindow, const float* xywh, int count) {
    const auto it = g_hidden.find(windowOf(nativeWindow));
    if (it == g_hidden.end()) return;
    it->second.drag.clear();
    for (int i = 0; i < count; ++i)
        it->second.drag.push_back({xywh[4 * i], xywh[4 * i + 1], xywh[4 * i + 2], xywh[4 * i + 3]});
}

// No OS fullscreen toggle exists for an ordinary window here (title_bar.h).
bool setUserFullscreenEnabled(void*, bool) { return true; }

}  // namespace platwin
