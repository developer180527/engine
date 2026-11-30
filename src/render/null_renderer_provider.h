#pragma once
// The null renderer behind the renderer contract (include/eng/eng_renderer.h,
// DR-0039): draws nothing, keeps every rule. null_renderer_provider.cpp.
#include <eng/eng_renderer.h>

extern "C" const EngRendererProvider* engRendererNoneProvider(void);
