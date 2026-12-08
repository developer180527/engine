#pragma once
// wgpu_surface — what wgpu presents into, made from the engine's window.
//
// The platform hands a renderer its OS window (an NSWindow* on macOS, as bgfx
// takes it). wgpu takes the surface itself; on Apple that is a CAMetalLayer*
// (WGPUSurfaceSourceMetalLayer). This makes one on the window's content view,
// or reuses the one already there, and says how many pixels it has. One file
// per platform: macOS now, the others with their ports.
#include <cstdint>

namespace wgpusurf {

struct Surface {
    void*    layer = nullptr;   // what WGPUSurfaceSourceMetalLayer.layer takes
    uint32_t width = 0;         // pixels
    uint32_t height = 0;
};

// Null layer when the window cannot carry one, with nothing changed.
Surface attach(void* nativeWindow);

}  // namespace wgpusurf
