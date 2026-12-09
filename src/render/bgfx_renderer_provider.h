#pragma once
// The bgfx renderer behind the renderer contract (include/eng/eng_renderer.h,
// DR-0039, WO-099): `forward-bgfx`. bgfx_renderer_provider.cpp.
#include <eng/eng_renderer.h>

// Hidden: linked into the engine and found by the C API (WO-099), never one
// of libeng's exports, which are the public headers' eng* alone (eng_exports).
#if defined(_WIN32)
extern "C" const EngRendererProvider* engRendererForwardBgfxProvider(void);
#else
extern "C" __attribute__((visibility("hidden"))) const EngRendererProvider* engRendererForwardBgfxProvider(void);
#endif
