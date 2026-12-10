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

// For tests: the UI atlases of a forward-bgfx made by create (`self`), on its
// frame thread. `kept`: atlases held now; `uploads`: pages uploaded so far. A
// UI's atlas is uploaded once and kept until the packet says it ended
// (contract 8). Zeros without game UI.
struct ForwardBgfxUiAtlases { uint64_t kept = 0, uploads = 0; };
#if defined(_WIN32)
ForwardBgfxUiAtlases forwardBgfxUiAtlases(void* self);
#else
__attribute__((visibility("hidden"))) ForwardBgfxUiAtlases forwardBgfxUiAtlases(void* self);
#endif
