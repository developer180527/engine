#pragma once
// The bgfx renderer behind the renderer contract (include/eng/eng_renderer.h,
// DR-0039, WO-099): `forward-bgfx`. bgfx_renderer_provider.cpp.
#include <eng/eng_renderer.h>

extern "C" const EngRendererProvider* engRendererForwardBgfxProvider(void);
