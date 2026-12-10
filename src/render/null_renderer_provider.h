#pragma once
// The null renderer behind the renderer contract (include/eng/eng_renderer.h,
// DR-0039): draws nothing, keeps every rule. null_renderer_provider.cpp.
#include <eng/eng_renderer.h>

// Hidden, as forward-bgfx's is: the runtime makes it for a `none` project
// (WO-099), and libeng's exports are the public headers' eng* alone.
#if defined(_WIN32)
extern "C" const EngRendererProvider* engRendererNoneProvider(void);
#else
extern "C" __attribute__((visibility("hidden"))) const EngRendererProvider* engRendererNoneProvider(void);
#endif
