// ── null_renderer_provider — EngRendererProvider that draws nothing ─────────
// DR-0039. The renderer a project gets with "renderer": "none" once the runtime
// drives renderers through include/eng/eng_renderer.h, and the first renderer
// the conformance suite (tests/renderer_conformance/) holds to the contract.
//
// It draws nothing, correctly: every rule of the contract is kept (threads,
// the frame order, surfaces and their staleness, argument checks, reasons),
// because a do-nothing renderer that accepted anything would teach callers
// mistakes the real ones refuse. It reads nothing from the world and acquires
// no asset. present() never reports a presented frame, so the engine paces
// itself.
//
// Plain C++ over the header and the standard library: no engine header, no
// flecs, no third party.
#include "render/null_renderer_provider.h"

#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <new>
#include <string>
#include <thread>
#include <unordered_map>

namespace {

struct Surface {
    EngSurfaceKind kind;
    uint32_t width, height;
};

struct NullRenderer {
    std::thread::id frameThread;
    std::unordered_map<EngSurface, Surface> surfaces;
    EngSurface nextSurface = 1;   // never reused while the renderer lives
    bool extracted = false;       // an extract waits for its present
    uint64_t frames = 0;
    std::string error;
};

constexpr EngRendererCaps kCaps = ENG_RENDERER_CAP_WINDOW | ENG_RENDERER_CAP_HEADLESS;

NullRenderer* self(void* p) { return static_cast<NullRenderer*>(p); }

#if defined(__GNUC__)
EngResult fail(NullRenderer* r, EngResult code, const char* fmt, ...) __attribute__((format(printf, 3, 4)));
#endif
EngResult fail(NullRenderer* r, EngResult code, const char* fmt, ...) {
    char buf[256];
    va_list ap;
    va_start(ap, fmt);
    std::vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    r->error = buf;
    return code;
}

// Every call starts here: the right object, on the frame thread.
EngResult enter(NullRenderer* r, const char* fn) {
    if (std::this_thread::get_id() != r->frameThread)
        return fail(r, ENG_ERROR_WRONG_THREAD, "%s: called off the frame thread (the thread that created the renderer)", fn);
    return ENG_OK;
}

const char* kindName(EngSurfaceKind k) {
    switch (k) {
        case ENG_SURFACE_WINDOW: return "window";
        case ENG_SURFACE_OFFSCREEN: return "offscreen";
        case ENG_SURFACE_EDITOR_VIEWPORT: return "editor viewport";
        default: return "unknown";
    }
}

void copyReason(const char* text, char* out, uint32_t cap) {
    if (!out || cap == 0) return;
    const size_t n = std::strlen(text) < cap - 1 ? std::strlen(text) : cap - 1;
    std::memcpy(out, text, n);
    out[n] = '\0';
}

EngResult create(const EngRendererCreateDesc* d, void** out, char* reason, uint32_t cap) {
    if (out) *out = nullptr;
    if (!out || !d || d->struct_size < sizeof(EngRendererCreateDesc)) {
        copyReason("create: desc is NULL or its struct_size is smaller than EngRendererCreateDesc", reason, cap);
        return ENG_ERROR_INVALID_ARGUMENT;
    }
    if (d->contract_version != ENG_RENDERER_CONTRACT_VERSION) {
        char buf[160];
        std::snprintf(buf, sizeof buf, "create: the engine speaks renderer contract %u, and 'none' was built for %u",
                      d->contract_version, ENG_RENDERER_CONTRACT_VERSION);
        copyReason(buf, reason, cap);
        return ENG_ERROR_ABI_MISMATCH;
    }
    if (!d->world || !d->host || d->host->struct_size < sizeof(EngRendererHost)) {
        copyReason("create: no world, or no host (or its struct_size is too small)", reason, cap);
        return ENG_ERROR_INVALID_ARGUMENT;
    }
    auto* r = new (std::nothrow) NullRenderer();
    if (!r) {
        copyReason("create: out of memory", reason, cap);
        return ENG_ERROR_OUT_OF_MEMORY;
    }
    r->frameThread = std::this_thread::get_id();
    *out = r;
    copyReason("", reason, cap);
    return ENG_OK;
}

void destroy(void* p) { delete self(p); }

uint32_t lastError(void* p, char* buf, uint32_t cap) {
    if (!p) return 0;
    copyReason(self(p)->error.c_str(), buf, cap);
    return (uint32_t)self(p)->error.size();
}

bool supports(EngSurfaceKind k) {
    switch (k) {
        case ENG_SURFACE_WINDOW: return (kCaps & ENG_RENDERER_CAP_WINDOW) != 0;
        case ENG_SURFACE_OFFSCREEN: return (kCaps & (ENG_RENDERER_CAP_WINDOW | ENG_RENDERER_CAP_HEADLESS)) != 0;
        case ENG_SURFACE_EDITOR_VIEWPORT: return (kCaps & ENG_RENDERER_CAP_EDITOR) != 0;
        default: return false;
    }
}

EngResult createSurface(void* p, const EngSurfaceDesc* d, EngSurface* out) {
    if (!p) return ENG_ERROR_INVALID_ARGUMENT;
    NullRenderer* r = self(p);
    if (EngResult e = enter(r, "create_surface")) return e;
    if (out) *out = 0;
    if (!out || !d || d->struct_size < sizeof(EngSurfaceDesc))
        return fail(r, ENG_ERROR_INVALID_ARGUMENT, "create_surface: desc or out is NULL, or struct_size is too small");
    if (d->kind > ENG_SURFACE_EDITOR_VIEWPORT)
        return fail(r, ENG_ERROR_INVALID_ARGUMENT, "create_surface: kind %u is not a surface kind", d->kind);
    if (!supports(d->kind))
        return fail(r, ENG_ERROR_UNSUPPORTED, "create_surface: the 'none' renderer has no %s surfaces", kindName(d->kind));
    if (d->width == 0 || d->height == 0)
        return fail(r, ENG_ERROR_INVALID_ARGUMENT, "create_surface: %ux%u, and neither may be 0", d->width, d->height);
    if (d->flags & ~(EngSurfaceFlags)ENG_SURFACE_F_HDR)
        return fail(r, ENG_ERROR_INVALID_ARGUMENT, "create_surface: unknown flags 0x%x", d->flags);
    if (d->reserved)
        return fail(r, ENG_ERROR_INVALID_ARGUMENT, "create_surface: reserved is not zero");
    if (d->kind == ENG_SURFACE_WINDOW ? d->native_window == nullptr : (d->native_window || d->native_display))
        return fail(r, ENG_ERROR_INVALID_ARGUMENT,
                    d->kind == ENG_SURFACE_WINDOW ? "create_surface: a window surface needs native_window"
                                                  : "create_surface: native handles are for window surfaces only");
    const EngSurface id = r->nextSurface++;
    r->surfaces[id] = {d->kind, d->width, d->height};
    *out = id;
    return ENG_OK;
}

EngResult resizeSurface(void* p, EngSurface s, uint32_t w, uint32_t h) {
    if (!p) return ENG_ERROR_INVALID_ARGUMENT;
    NullRenderer* r = self(p);
    if (EngResult e = enter(r, "resize_surface")) return e;
    auto it = r->surfaces.find(s);
    if (it == r->surfaces.end())
        return fail(r, s && s < r->nextSurface ? ENG_ERROR_STALE_HANDLE : ENG_ERROR_INVALID_ARGUMENT,
                    "resize_surface: surface %u %s", s, s && s < r->nextSurface ? "was destroyed" : "was never made");
    if (w == 0 || h == 0) return fail(r, ENG_ERROR_INVALID_ARGUMENT, "resize_surface: %ux%u, and neither may be 0", w, h);
    it->second.width = w;
    it->second.height = h;
    return ENG_OK;
}

void destroySurface(void* p, EngSurface s) {
    if (!p || enter(self(p), "destroy_surface") != ENG_OK) return;
    self(p)->surfaces.erase(s);
}

EngResult checkView(NullRenderer* r, uint32_t i, const EngRenderView& v) {
    auto it = r->surfaces.find(v.surface);
    if (it == r->surfaces.end())
        return fail(r, v.surface && v.surface < r->nextSurface ? ENG_ERROR_STALE_HANDLE : ENG_ERROR_INVALID_ARGUMENT,
                    "extract: view %u draws into surface %u, which %s", i, v.surface,
                    v.surface && v.surface < r->nextSurface ? "was destroyed" : "was never made");
    if (v.flags & ~(EngViewFlags)ENG_VIEW_F_CLEAR) return fail(r, ENG_ERROR_INVALID_ARGUMENT, "extract: view %u has unknown flags 0x%x", i, v.flags);
    for (uint32_t w : v.reserved)
        if (w) return fail(r, ENG_ERROR_INVALID_ARGUMENT, "extract: view %u's reserved words are not zero", i);
    if (v.projection > ENG_PROJECTION_ORTHOGRAPHIC)
        return fail(r, ENG_ERROR_INVALID_ARGUMENT, "extract: view %u's projection %u is not a projection", i, v.projection);
    if (v.tone_mapper > ENG_TONE_MAPPER_PBR_NEUTRAL)
        return fail(r, ENG_ERROR_INVALID_ARGUMENT, "extract: view %u's tone mapper %u is not a tone mapper", i, v.tone_mapper);
    const Surface& s = it->second;
    const bool whole = !v.viewport[0] && !v.viewport[1] && !v.viewport[2] && !v.viewport[3];
    if (!whole && (v.viewport[2] == 0 || v.viewport[3] == 0 || (uint64_t)v.viewport[0] + v.viewport[2] > s.width ||
                   (uint64_t)v.viewport[1] + v.viewport[3] > s.height))
        return fail(r, ENG_ERROR_INVALID_ARGUMENT, "extract: view %u's viewport %u,%u %ux%u is not inside its %ux%u surface", i,
                    v.viewport[0], v.viewport[1], v.viewport[2], v.viewport[3], s.width, s.height);
    return ENG_OK;
}

EngResult extract(void* p, const EngFramePacket* f) {
    if (!p) return ENG_ERROR_INVALID_ARGUMENT;
    NullRenderer* r = self(p);
    if (EngResult e = enter(r, "extract")) return e;
    if (r->extracted) return fail(r, ENG_ERROR_REFUSED, "extract: the last extract has not been presented");
    if (!f || f->struct_size < sizeof(EngFramePacket))
        return fail(r, ENG_ERROR_INVALID_ARGUMENT, "extract: packet is NULL or its struct_size is too small");
    if (f->reserved) return fail(r, ENG_ERROR_INVALID_ARGUMENT, "extract: the packet's reserved word is not zero");
    if ((f->view_count && !f->views) || (f->debug_line_count && !f->debug_lines) ||
        (f->reloaded_asset_count && !f->reloaded_assets))
        return fail(r, ENG_ERROR_INVALID_ARGUMENT, "extract: a count is not zero and its array is NULL");
    for (uint32_t i = 0; i < f->view_count; ++i)
        if (EngResult e = checkView(r, i, f->views[i])) return e;
    for (uint32_t i = 0; i < f->debug_line_count; ++i)
        if (f->debug_lines[i].reserved) return fail(r, ENG_ERROR_INVALID_ARGUMENT, "extract: debug line %u's reserved word is not zero", i);
    r->extracted = true;
    return ENG_OK;
}

EngResult present(void* p, EngPresentInfo* out) {
    if (!p) return ENG_ERROR_INVALID_ARGUMENT;
    NullRenderer* r = self(p);
    if (EngResult e = enter(r, "present")) return e;
    if (!r->extracted) return fail(r, ENG_ERROR_REFUSED, "present: nothing was extracted since the last present");
    if (out && out->struct_size < sizeof(EngPresentInfo))
        return fail(r, ENG_ERROR_INVALID_ARGUMENT, "present: out's struct_size is too small");
    r->extracted = false;
    ++r->frames;
    if (out) {
        out->presented = ENG_FALSE;   // nothing reached a window
        out->gpu_time_ns = 0;
    }
    return ENG_OK;
}

EngResult stats(void* p, EngRendererFrameStats* out) {
    if (!p) return ENG_ERROR_INVALID_ARGUMENT;
    NullRenderer* r = self(p);
    if (EngResult e = enter(r, "stats.get")) return e;
    if (!out || out->struct_size < sizeof(EngRendererFrameStats))
        return fail(r, ENG_ERROR_INVALID_ARGUMENT, "stats.get: out is NULL or its struct_size is too small");
    out->draws = 0;
    out->triangles = out->gpu_time_ns = out->gpu_memory_bytes = 0;
    return ENG_OK;
}

const EngRendererStats kStats = {(uint32_t)sizeof(EngRendererStats), 1u, stats};

const void* queryInterface(void* p, const char* name, uint32_t version) {
    if (!p || !name || enter(self(p), "query_interface") != ENG_OK) return nullptr;
    if (std::strcmp(name, ENG_RENDERER_STATS) == 0 && version == 1) return &kStats;
    return nullptr;   // no picking, no capture, no shaders to reload
}

const EngRendererProvider kTable = {
    (uint32_t)sizeof(EngRendererProvider), ENG_RENDERER_CONTRACT_VERSION, "none", kCaps,
    0u, nullptr,   // it loads nothing, so it reads no cook profile
    create, destroy, lastError, createSurface, resizeSurface, destroySurface, extract, present, queryInterface,
};

}  // namespace

extern "C" const EngRendererProvider* engRendererNoneProvider(void) { return &kTable; }
