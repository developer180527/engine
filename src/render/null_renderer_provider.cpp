// ── null_renderer_provider — EngRendererProvider that draws nothing ─────────
// DR-0039. The renderer a project gets with "renderer": "none" once the runtime
// drives renderers through include/eng/eng_renderer.h, and the first renderer
// the conformance suite (tests/renderer_conformance/) holds to the contract.
//
// It draws nothing, correctly: every rule of the contract is kept (threads,
// the frame order, surfaces and their staleness, argument checks, reasons),
// because a do-nothing renderer that accepted anything would teach callers
// mistakes the real ones refuse. The rules are renderer_provider_kit.h's,
// which every renderer shares. It reads nothing from the world and acquires
// no asset. present() never reports a presented frame, so the engine paces
// itself.
//
// Plain C++ over the header and the standard library: no engine header, no
// flecs, no third party.
#include "render/null_renderer_provider.h"

#include "render/renderer_provider_kit.h"

namespace {

struct NullRenderer final : rendererkit::Renderer {
    static constexpr const char* kName = "none";
    static constexpr EngRendererCaps kCaps = ENG_RENDERER_CAP_WINDOW | ENG_RENDERER_CAP_HEADLESS;
    static constexpr const char* const* kProfiles = nullptr;   // it loads nothing, so it reads no cook profile
    static constexpr uint32_t kProfileCount = 0;
    static constexpr uint32_t kMaxUiCount = 0;   // no CAP_UI

    const void* part(const char* name, uint32_t version) override;   // stats (all zero); no picking, capture or reload
};

EngResult stats(void* p, EngRendererFrameStats* out) {
    return rendererkit::call<NullRenderer>(p, "stats.get", [&](NullRenderer* r) -> EngResult {
        if (!out || out->struct_size < sizeof(EngRendererFrameStats))
            return r->fail(ENG_ERROR_INVALID_ARGUMENT, "stats.get: out is NULL or its struct_size is too small");
        out->draws = 0;
        out->triangles = out->gpu_time_ns = out->gpu_memory_bytes = 0;
        return ENG_OK;
    });
}

const EngRendererStats kStats = {(uint32_t)sizeof(EngRendererStats), 1u, stats};

const void* NullRenderer::part(const char* name, uint32_t version) {
    return std::strcmp(name, ENG_RENDERER_STATS) == 0 && version == 1 ? &kStats : nullptr;
}

}  // namespace

extern "C" const EngRendererProvider* engRendererNoneProvider(void) { return rendererkit::table<NullRenderer>(); }
