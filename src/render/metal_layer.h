#pragma once
// metal_layer — what a renderer on Apple presents into, made from the
// engine's window.
//
// The platform hands a renderer its OS window (an NSWindow* on macOS, as bgfx
// takes it). wgpu (WGPUSurfaceSourceMetalLayer) and librhi (rhiCreateSwapchain)
// both take a CAMetalLayer* instead. This makes one on the window's content
// view, or reuses the one already there, and says how many pixels it has.
// Shared by the wgpu (WO-146) and librhi (WO-090) renderers; macOS now, iOS
// with WO-132.
#include <cstdint>

namespace metallayer {

struct Surface {
    void*    layer = nullptr;   // a CAMetalLayer*
    uint32_t width = 0;         // pixels
    uint32_t height = 0;
};

// Null layer when the window cannot carry one, with nothing changed.
Surface attach(void* nativeWindow);

}  // namespace metallayer
