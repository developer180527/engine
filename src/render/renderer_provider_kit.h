#pragma once
// ── renderer_provider_kit — the contract's bookkeeping, once (WO-099) ───────
//
// Every renderer behind include/eng/eng_renderer.h keeps the same rules
// before it draws anything: the frame thread, the frame order, surfaces and
// their staleness, argument checks, reasons by name. They are here, so each
// renderer (none, forward-bgfx, then wgpu's and librhi's) implements only
// what it draws, and none of them keeps the rules a little differently.
//
// A renderer derives from rendererkit::Renderer and overrides its hooks; each
// hook is called only after the kit has checked the call (the right thread,
// a well-formed argument, a live surface, the frame order), and a hook that
// fails says why with fail(). rendererkit::table<T>() is its table, static.
// T names itself with
//     static constexpr const char* kName;              // its manifest's name
//     static constexpr EngRendererCaps kCaps;
//     static constexpr const char* const* kProfiles;   // its cook profiles (may be null)
//     static constexpr uint32_t kProfileCount;
//     static constexpr uint32_t kMaxUiCount;           // with CAP_UI, >= 1; else 0
// An optional part's function is rendererkit::call<T>(self, "part.fn", body):
// the thread, a lost device and the exception barrier, as every table
// function has.
//
// Nothing unwinds out of the table (the contract's rule): every function runs
// behind a barrier that turns std::bad_alloc into ENG_ERROR_OUT_OF_MEMORY and
// any other exception into ENG_ERROR_INTERNAL, its reason by name. A hook
// that returns ENG_ERROR_DEVICE_LOST latches it: every later call but destroy
// (and last_error) returns it, and no hook runs again until destroy.
//
// Plain C++ over the header and the standard library: no engine header.
#include <eng/eng_renderer.h>

#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <exception>
#include <new>
#include <string>
#include <thread>
#include <unordered_map>

namespace rendererkit {

struct Surface {
    EngSurfaceKind kind = ENG_SURFACE_OFFSCREEN;
    uint32_t width = 0, height = 0;
    EngSurfaceFlags flags = 0;
    void* nativeWindow = nullptr;    // window surfaces only: valid until destroy_surface returns
    void* nativeDisplay = nullptr;
};

inline const char* kindName(EngSurfaceKind k) {
    switch (k) {
        case ENG_SURFACE_WINDOW: return "window";
        case ENG_SURFACE_OFFSCREEN: return "offscreen";
        case ENG_SURFACE_EDITOR_VIEWPORT: return "editor viewport";
        default: return "unknown";
    }
}

inline void copyReason(const char* text, char* out, uint32_t cap) {
    if (!out || cap == 0) return;
    const size_t len = std::strlen(text);
    const size_t n = len < cap - 1 ? len : cap - 1;
    std::memcpy(out, text, n);
    out[n] = '\0';
}

class Renderer {
public:
    virtual ~Renderer() = default;

    // ── Hooks: each after the kit's checks ──
    // After create's desc checks. A failure's reason goes into `why`; the
    // object is then deleted without destroy's hook.
    virtual EngResult init(const EngRendererCreateDesc&, std::string& /*why*/) { return ENG_OK; }
    // A surface the kit accepted (kind by caps, size, flags, handles), not
    // yet in surfaces(): make what draws into it, or fail() and it is not made.
    virtual EngResult surfaceMade(EngSurface, const Surface&) { return ENG_OK; }
    // A live surface's new size, not yet in surfaces(): it is there only when
    // this succeeds. A failure keeps the surface as it was, drawing at its old
    // size, so make the new before letting the old go.
    virtual EngResult surfaceResized(EngSurface, const Surface&) { return ENG_OK; }
    // Before it leaves surfaces(), and for each one still alive at destroy.
    virtual void surfaceGone(EngSurface) {}
    // A packet the kit checked (every view's surface live, its flags, enums,
    // viewport and reserved words): capture the frame. A failure is no frame.
    virtual EngResult extracted(const EngFramePacket&) { return ENG_OK; }
    // Draw and present what extracted captured. `info` starts presented
    // false, no GPU time. INVALID_ARGUMENT, REFUSED or WRONG_THREAD keep the
    // frame waiting (the contract's rule: they did nothing); any other
    // failure drops it.
    virtual EngResult presented(EngPresentInfo& /*info*/) { return ENG_OK; }
    // An optional part by name and version, or null (the kit refuses a null
    // name and the wrong thread first).
    virtual const void* part(const char* /*name*/, uint32_t /*version*/) { return nullptr; }
    // Another world, between frames and not the one it reads (contract 7):
    // end what was made through the old (still alive now), and read the new
    // from the next extract on. A failure keeps the old world.
    virtual EngResult worldChanged(EngWorld* /*world*/) { return ENG_OK; }
    // Before destroy deletes it, every surface already gone.
    virtual void shutdown() {}

    // ── For the renderer ──
    const std::unordered_map<EngSurface, Surface>& surfaces() const { return m_surfaces; }
    const Surface* surface(EngSurface s) const {
        auto it = m_surfaces.find(s);
        return it == m_surfaces.end() ? nullptr : &it->second;
    }
    const char* name() const { return m_name; }
    EngWorld* world() const { return m_world; }
#if defined(__GNUC__)
    __attribute__((format(printf, 3, 4)))
#endif
    EngResult fail(EngResult code, const char* fmt, ...) {
        char buf[320];
        va_list ap;
        va_start(ap, fmt);
        std::vsnprintf(buf, sizeof buf, fmt, ap);
        va_end(ap);
        try {
            m_error = buf;
        } catch (...) {   // no memory for the reason: the code still says what happened
            m_error.clear();
        }
        return code;
    }
    // On the frame thread? No reason is written when not: the frame thread
    // may be reading or writing it (BUG-0154).
    bool onFrameThread() const { return std::this_thread::get_id() == m_frameThread; }

private:
    template <class T> friend struct Table;
    template <class R, class F> friend EngResult barrier(R*, const char*, F&&) noexcept;
    std::thread::id m_frameThread;
    std::unordered_map<EngSurface, Surface> m_surfaces;
    EngSurface m_nextSurface = 1;   // never reused while the renderer lives
    bool m_extracted = false;       // an extract waits for its present
    bool m_lost = false;            // a hook said DEVICE_LOST: every call but destroy says it again
    std::string m_error;
    const char* m_name = "";
    EngRendererCaps m_caps = 0;
    EngWorld* m_world = nullptr;    // create's, then set_world's

    bool supports(EngSurfaceKind k) const {
        switch (k) {
            case ENG_SURFACE_WINDOW: return (m_caps & ENG_RENDERER_CAP_WINDOW) != 0;
            case ENG_SURFACE_OFFSCREEN: return (m_caps & (ENG_RENDERER_CAP_WINDOW | ENG_RENDERER_CAP_HEADLESS)) != 0;
            case ENG_SURFACE_EDITOR_VIEWPORT: return (m_caps & ENG_RENDERER_CAP_EDITOR) != 0;
            default: return false;
        }
    }
    bool wasMade(EngSurface s) const { return s && s < m_nextSurface; }
    EngResult missing(const char* call, EngSurface s) {
        return fail(wasMade(s) ? ENG_ERROR_STALE_HANDLE : ENG_ERROR_INVALID_ARGUMENT, "%s: surface %u %s", call, s,
                    wasMade(s) ? "was destroyed" : "was never made");
    }
    EngResult checkView(uint32_t i, const EngRenderView& v) {
        const Surface* s = surface(v.surface);
        if (!s)
            return fail(wasMade(v.surface) ? ENG_ERROR_STALE_HANDLE : ENG_ERROR_INVALID_ARGUMENT,
                        "extract: view %u draws into surface %u, which %s", i, v.surface,
                        wasMade(v.surface) ? "was destroyed" : "was never made");
        if (v.flags & ~(EngViewFlags)ENG_VIEW_F_CLEAR)
            return fail(ENG_ERROR_INVALID_ARGUMENT, "extract: view %u has unknown flags 0x%x", i, v.flags);
        for (uint32_t w : v.reserved)
            if (w) return fail(ENG_ERROR_INVALID_ARGUMENT, "extract: view %u's reserved words are not zero", i);
        if (!(v.output_headroom >= 0.0f) || v.output_headroom > 1e6f)   // NaN fails the first; 1e6: no display, so inf
            return fail(ENG_ERROR_INVALID_ARGUMENT, "extract: view %u's output_headroom %g is not a finite 0 or more", i,
                        double(v.output_headroom));
        if (v.projection > ENG_PROJECTION_ORTHOGRAPHIC)
            return fail(ENG_ERROR_INVALID_ARGUMENT, "extract: view %u's projection %u is not a projection", i, v.projection);
        if (v.tone_mapper > ENG_TONE_MAPPER_PBR_NEUTRAL)
            return fail(ENG_ERROR_INVALID_ARGUMENT, "extract: view %u's tone mapper %u is not a tone mapper", i,
                        v.tone_mapper);
        const bool whole = !v.viewport[0] && !v.viewport[1] && !v.viewport[2] && !v.viewport[3];
        if (!whole && (v.viewport[2] == 0 || v.viewport[3] == 0 ||
                       (uint64_t)v.viewport[0] + v.viewport[2] > s->width ||
                       (uint64_t)v.viewport[1] + v.viewport[3] > s->height))
            return fail(ENG_ERROR_INVALID_ARGUMENT, "extract: view %u's viewport %u,%u %ux%u is not inside its %ux%u surface",
                        i, v.viewport[0], v.viewport[1], v.viewport[2], v.viewport[3], s->width, s->height);
        return ENG_OK;
    }

    // A UI draw list (contract 3): its surface alive, its arrays there, every
    // chunk, batch and index inside what it was given. What a list draws
    // from (an atlas page, an image) a renderer looks up and skips if absent.
    EngResult checkUi(uint32_t i, const EngUiDrawList& u) {
        if (!surface(u.surface))
            return fail(wasMade(u.surface) ? ENG_ERROR_STALE_HANDLE : ENG_ERROR_INVALID_ARGUMENT,
                        "extract: UI %u draws over surface %u, which %s", i, u.surface,
                        wasMade(u.surface) ? "was destroyed" : "was never made");
        for (float c : u.clear_color)
            if (!(c >= 0.0f && c <= 1.0f))   // NaN fails both
                return fail(ENG_ERROR_INVALID_ARGUMENT, "extract: UI %u's clear colour is not in [0,1]", i);
        if ((u.vertex_count && !u.vertices) || (u.index_count && !u.indices) || (u.batch_count && !u.batches) ||
            (u.chunk_count && !u.chunks) || (u.atlas_page_count && !u.atlas_pages))
            return fail(ENG_ERROR_INVALID_ARGUMENT, "extract: UI %u has a count that is not zero and its array NULL", i);
        if (u.vertex_count && u.vertex_stride == 0)
            return fail(ENG_ERROR_INVALID_ARGUMENT, "extract: UI %u has vertices and a vertex_stride of 0", i);
        if (!(u.width > 0.0f) || !(u.height > 0.0f) || !(u.scale > 0.0f))
            return fail(ENG_ERROR_INVALID_ARGUMENT, "extract: UI %u's size %gx%g at scale %g is not positive", i,
                        (double)u.width, (double)u.height, (double)u.scale);
        for (uint32_t c = 0; c < u.chunk_count; ++c) {
            const EngUiChunk& k = u.chunks[c];
            if ((uint64_t)k.vertex_first + k.vertex_count > u.vertex_count ||
                (uint64_t)k.index_first + k.index_count > u.index_count ||
                (uint64_t)k.batch_first + k.batch_count > u.batch_count || k.vertex_count > 65536u)
                return fail(ENG_ERROR_INVALID_ARGUMENT,
                            "extract: UI %u's chunk %u reaches past its arrays, or holds over 65536 vertices", i, c);
            for (uint32_t x = 0; x < k.index_count; ++x)
                if (u.indices[k.index_first + x] >= k.vertex_count)
                    return fail(ENG_ERROR_INVALID_ARGUMENT, "extract: UI %u's chunk %u has an index past its %u vertices",
                                i, c, k.vertex_count);
            for (uint32_t b = 0; b < k.batch_count; ++b) {
                const EngUiBatch& d = u.batches[k.batch_first + b];
                if (d.reserved || d.texture_kind > 1 || (uint64_t)d.first + d.count > k.index_count)
                    return fail(ENG_ERROR_INVALID_ARGUMENT,
                                "extract: UI %u's batch %u is past its chunk's indices, of no texture kind, or has its "
                                "reserved word set", i, k.batch_first + b);
            }
        }
        for (uint32_t a = 0; a < u.atlas_page_count; ++a) {
            const EngUiAtlasPage& g = u.atlas_pages[a];
            if (g.reserved || (g.size && !g.r8))
                return fail(ENG_ERROR_INVALID_ARGUMENT, "extract: UI %u's atlas page %u has a size and no pixels", i, a);
        }
        return ENG_OK;
    }

    // A surface's picture as a UI image (contract 7): an id of its own, a live
    // surface that is not a window, and no UI showing it over that surface
    // (it would sample what it is drawing).
    EngResult checkSurfaceImage(uint32_t i, const EngFramePacket& f) {
        const EngUiSurfaceImage& m = f.ui_surface_images[i];
        if (!m.id || m.reserved)
            return fail(ENG_ERROR_INVALID_ARGUMENT, "extract: UI surface image %u has id 0 or its reserved word set", i);
        const Surface* s = surface(m.surface);
        if (!s)
            return fail(wasMade(m.surface) ? ENG_ERROR_STALE_HANDLE : ENG_ERROR_INVALID_ARGUMENT,
                        "extract: UI surface image %u shows surface %u, which %s", i, m.surface,
                        wasMade(m.surface) ? "was destroyed" : "was never made");
        if (s->kind == ENG_SURFACE_WINDOW)
            return fail(ENG_ERROR_INVALID_ARGUMENT, "extract: UI surface image %u shows window surface %u", i, m.surface);
        for (uint32_t k = 0; k < f.ui_image_count; ++k)
            if (f.ui_images[k].id == m.id)
                return fail(ENG_ERROR_INVALID_ARGUMENT, "extract: UI surface image %u's id is UI image %u's too", i, k);
        for (uint32_t k = 0; k < i; ++k)
            if (f.ui_surface_images[k].id == m.id)
                return fail(ENG_ERROR_INVALID_ARGUMENT, "extract: UI surface images %u and %u share an id", k, i);
        for (uint32_t k = 0; k < f.ui_count; ++k) {
            const EngUiDrawList& u = f.uis[k];
            if (u.surface != m.surface) continue;
            for (uint32_t b = 0; b < u.batch_count; ++b)
                if (u.batches[b].texture_kind == 1 && u.batches[b].texture == m.id)
                    return fail(ENG_ERROR_INVALID_ARGUMENT,
                                "extract: UI %u shows surface %u (UI surface image %u), which it draws over", k,
                                m.surface, i);
        }
        return ENG_OK;
    }
};

// The table's functions, for one renderer type.
// The barrier every table function runs behind: `body` returns an EngResult;
// an exception becomes OUT_OF_MEMORY or INTERNAL, its reason in `r` when there
// is one. DEVICE_LOST from it latches in `r`.
template <class R, class F> EngResult barrier(R* r, const char* call, F&& body) noexcept {
    EngResult e = ENG_ERROR_INTERNAL;
    try {
        e = body();
    } catch (const std::bad_alloc&) {
        e = r ? r->fail(ENG_ERROR_OUT_OF_MEMORY, "%s: out of memory", call) : ENG_ERROR_OUT_OF_MEMORY;
    } catch (const std::exception& x) {
        e = r ? r->fail(ENG_ERROR_INTERNAL, "%s: %s", call, x.what()) : ENG_ERROR_INTERNAL;
    } catch (...) {
        e = r ? r->fail(ENG_ERROR_INTERNAL, "%s: an exception that is not a std::exception", call) : ENG_ERROR_INTERNAL;
    }
    if (r && e == ENG_ERROR_DEVICE_LOST) r->m_lost = true;
    return e;
}

template <class T> struct Table {
    static T* self(void* p) { return static_cast<T*>(p); }
    // Where a call starts: the renderer, or null with `e` what to return
    // (INVALID_ARGUMENT for none, WRONG_THREAD off it, DEVICE_LOST once lost).
    static T* enter(void* p, EngResult& e) {
        if (!p) { e = ENG_ERROR_INVALID_ARGUMENT; return nullptr; }
        T* r = self(p);
        if (!r->onFrameThread()) { e = ENG_ERROR_WRONG_THREAD; return nullptr; }
        if (r->m_lost) { e = r->fail(ENG_ERROR_DEVICE_LOST, "the device was lost: destroy the renderer"); return nullptr; }
        e = ENG_OK;
        return r;
    }

    static EngResult create(const EngRendererCreateDesc* d, void** out, char* reason, uint32_t cap) {
        if (out) *out = nullptr;
        if (!out || !d || d->struct_size < sizeof(EngRendererCreateDesc)) {
            copyReason("create: desc is NULL or its struct_size is smaller than EngRendererCreateDesc", reason, cap);
            return ENG_ERROR_INVALID_ARGUMENT;
        }
        if (d->contract_version != ENG_RENDERER_CONTRACT_VERSION) {
            char buf[160];
            std::snprintf(buf, sizeof buf, "create: the engine speaks renderer contract %u, and '%s' was built for %u",
                          d->contract_version, T::kName, ENG_RENDERER_CONTRACT_VERSION);
            copyReason(buf, reason, cap);
            return ENG_ERROR_ABI_MISMATCH;
        }
        if (!d->world || !d->host || d->host->struct_size < sizeof(EngRendererHost) || !d->host->acquire_asset ||
            !d->host->release_asset || !d->host->find_asset || !d->host->get_pose) {
            copyReason("create: no world, or no host (its struct_size too small, or a function NULL)", reason, cap);
            return ENG_ERROR_INVALID_ARGUMENT;
        }
        T* r = nullptr;
        char thrown[256] = "";
        auto said = [&](const char* text) { std::snprintf(thrown, sizeof thrown, "create: %s", text); };
        EngResult e = ENG_OK;
        try {
            r = new T();
            r->m_frameThread = std::this_thread::get_id();
            r->m_name = T::kName;
            r->m_caps = T::kCaps;
            r->m_world = d->world;
            std::string why;
            e = r->init(*d, why);
            if (e != ENG_OK) {
                const std::string text = std::string("create: ") + (why.empty() ? "the renderer could not start" : why);
                copyReason(text.c_str(), reason, cap);
            }
        } catch (const std::bad_alloc&) {
            e = ENG_ERROR_OUT_OF_MEMORY;
            said("out of memory");
        } catch (const std::exception& x) {
            e = ENG_ERROR_INTERNAL;
            said(x.what());
        } catch (...) {
            e = ENG_ERROR_INTERNAL;
            said("an exception that is not a std::exception");
        }
        if (thrown[0]) copyReason(thrown, reason, cap);
        if (e != ENG_OK) {
            // What init made it frees as it unwinds; nothing of it was handed out.
            try { delete r; } catch (...) {}
            return e;
        }
        *out = r;
        copyReason("", reason, cap);
        return ENG_OK;
    }

    static void destroy(void* p) noexcept {
        if (!p || !self(p)->onFrameThread()) return;
        T* r = self(p);
        try {
            if (!r->m_lost)
                for (auto& [id, s] : r->m_surfaces) r->surfaceGone(id);
            r->m_surfaces.clear();
            r->shutdown();
        } catch (...) {}   // nothing unwinds out; what is left goes with the object
        try { delete r; } catch (...) {}
    }

    static uint32_t lastError(void* p, char* buf, uint32_t cap) noexcept {
        if (!p || !self(p)->onFrameThread()) {
            copyReason("", buf, cap);
            return 0;
        }
        copyReason(self(p)->m_error.c_str(), buf, cap);
        return (uint32_t)self(p)->m_error.size();
    }

    static EngResult createSurface(void* p, const EngSurfaceDesc* d, EngSurface* out) noexcept {
        if (out) *out = 0;
        EngResult e;
        T* r = enter(p, e);
        if (!r) return e;
        return barrier(r, "create_surface", [&]() -> EngResult {
            if (!out || !d || d->struct_size < sizeof(EngSurfaceDesc))
                return r->fail(ENG_ERROR_INVALID_ARGUMENT, "create_surface: desc or out is NULL, or struct_size is too small");
            if (d->kind > ENG_SURFACE_EDITOR_VIEWPORT)
                return r->fail(ENG_ERROR_INVALID_ARGUMENT, "create_surface: kind %u is not a surface kind", d->kind);
            if (!r->supports(d->kind))
                return r->fail(ENG_ERROR_UNSUPPORTED, "create_surface: the '%s' renderer has no %s surfaces", T::kName,
                               kindName(d->kind));
            if (d->width == 0 || d->height == 0)
                return r->fail(ENG_ERROR_INVALID_ARGUMENT, "create_surface: %ux%u, and neither may be 0", d->width,
                               d->height);
            if (d->flags & ~(EngSurfaceFlags)ENG_SURFACE_F_HDR)
                return r->fail(ENG_ERROR_INVALID_ARGUMENT, "create_surface: unknown flags 0x%x", d->flags);
            if (d->reserved) return r->fail(ENG_ERROR_INVALID_ARGUMENT, "create_surface: reserved is not zero");
            if ((d->flags & ENG_SURFACE_F_HDR) && d->kind != ENG_SURFACE_WINDOW)
                return r->fail(ENG_ERROR_INVALID_ARGUMENT, "create_surface: HDR is for window surfaces only, not %s",
                               kindName(d->kind));
            if ((d->flags & ENG_SURFACE_F_HDR) && !(r->m_caps & ENG_RENDERER_CAP_HDR_OUTPUT))
                return r->fail(ENG_ERROR_UNSUPPORTED, "create_surface: the '%s' renderer makes no HDR windows",
                               T::kName);
            if (d->kind == ENG_SURFACE_WINDOW ? d->native_window == nullptr : (d->native_window || d->native_display))
                return r->fail(ENG_ERROR_INVALID_ARGUMENT,
                               d->kind == ENG_SURFACE_WINDOW ? "create_surface: a window surface needs native_window"
                                                             : "create_surface: native handles are for window surfaces only");
            Surface s;
            s.kind = d->kind;
            s.width = d->width;
            s.height = d->height;
            s.flags = d->flags;
            s.nativeWindow = d->native_window;
            s.nativeDisplay = d->native_display;
            const EngSurface id = r->m_nextSurface;
            // Room in the table first: a throw after surfaceMade would leave
            // what it made with no surface to free it by.
            r->m_surfaces.reserve(r->m_surfaces.size() + 1);
            if (EngResult made = r->surfaceMade(id, s)) return made;
            ++r->m_nextSurface;
            r->m_surfaces.emplace(id, s);
            *out = id;
            return ENG_OK;
        });
    }

    static EngResult resizeSurface(void* p, EngSurface s, uint32_t w, uint32_t h) noexcept {
        EngResult e;
        T* r = enter(p, e);
        if (!r) return e;
        return barrier(r, "resize_surface", [&]() -> EngResult {
            auto it = r->m_surfaces.find(s);
            if (it == r->m_surfaces.end()) return r->missing("resize_surface", s);
            if (w == 0 || h == 0)
                return r->fail(ENG_ERROR_INVALID_ARGUMENT, "resize_surface: %ux%u, and neither may be 0", w, h);
            Surface next = it->second;
            next.width = w;
            next.height = h;
            if (EngResult done = r->surfaceResized(s, next)) return done;   // kept as it was
            it->second = next;
            return ENG_OK;
        });
    }

    static void destroySurface(void* p, EngSurface s) noexcept {
        if (!p || !self(p)->onFrameThread()) return;
        T* r = self(p);
        if (!r->m_surfaces.count(s)) return;
        // Lost: the kit forgets it; the renderer frees what is left at destroy.
        if (!r->m_lost) barrier(r, "destroy_surface", [&] { r->surfaceGone(s); return ENG_OK; });
        r->m_surfaces.erase(s);
    }

    static EngResult extract(void* p, const EngFramePacket* f) noexcept {
        EngResult e;
        T* r = enter(p, e);
        if (!r) return e;
        return barrier(r, "extract", [&]() -> EngResult {
            if (r->m_extracted) return r->fail(ENG_ERROR_REFUSED, "extract: the last extract has not been presented");
            if (!f || f->struct_size < sizeof(EngFramePacket))
                return r->fail(ENG_ERROR_INVALID_ARGUMENT, "extract: packet is NULL or its struct_size is too small");
            if (f->reserved) return r->fail(ENG_ERROR_INVALID_ARGUMENT, "extract: the packet's reserved word is not zero");
            if ((f->view_count && !f->views) || (f->debug_line_count && !f->debug_lines) ||
                (f->reloaded_asset_count && !f->reloaded_assets))
                return r->fail(ENG_ERROR_INVALID_ARGUMENT, "extract: a count is not zero and its array is NULL");
            for (uint32_t i = 0; i < f->view_count; ++i)
                if (EngResult v = r->checkView(i, f->views[i])) return v;
            for (uint32_t i = 0; i < f->debug_line_count; ++i)
                if (f->debug_lines[i].reserved)
                    return r->fail(ENG_ERROR_INVALID_ARGUMENT, "extract: debug line %u's reserved word is not zero", i);
            if ((f->ui_count && !f->uis) || (f->ui_image_count && !f->ui_images) ||
                (f->ui_surface_image_count && !f->ui_surface_images))
                return r->fail(ENG_ERROR_INVALID_ARGUMENT, "extract: a UI count is not zero and its array is NULL");
            if (f->reserved2) return r->fail(ENG_ERROR_INVALID_ARGUMENT, "extract: the packet's reserved2 is not zero");
            if ((T::kCaps & ENG_RENDERER_CAP_UI) && f->ui_count > T::kMaxUiCount)
                return r->fail(ENG_ERROR_INVALID_ARGUMENT, "extract: %u UIs, and '%s' draws at most %u a frame",
                               f->ui_count, T::kName, T::kMaxUiCount);
            for (uint32_t i = 0; i < f->ui_count; ++i)
                if (EngResult u = r->checkUi(i, f->uis[i])) return u;
            for (uint32_t i = 0; i < f->ui_image_count; ++i) {
                const EngUiTexture& m = f->ui_images[i];
                if (!m.id || !m.rgba8 || !m.width || !m.height || m.width > 16384 || m.height > 16384)
                    return r->fail(ENG_ERROR_INVALID_ARGUMENT,
                                   "extract: UI image %u has id 0, no pixels, or a size of 0 or past 16384", i);
            }
            for (uint32_t i = 0; i < f->ui_surface_image_count; ++i)
                if (EngResult x = r->checkSurfaceImage(i, *f)) return x;
            if (f->ended_ui_count && !f->ended_uis)
                return r->fail(ENG_ERROR_INVALID_ARGUMENT, "extract: ended_ui_count is not zero and ended_uis is NULL");
            if (f->reserved3) return r->fail(ENG_ERROR_INVALID_ARGUMENT, "extract: the packet's reserved3 is not zero");
            for (uint32_t i = 0; i < f->ended_ui_count; ++i) {   // a handful a frame, rarely any
                const uint32_t id = f->ended_uis[i];
                for (uint32_t k = 0; k < i; ++k)
                    if (f->ended_uis[k] == id)
                        return r->fail(ENG_ERROR_INVALID_ARGUMENT, "extract: UI %u is ended twice in one packet", id);
                for (uint32_t k = 0; k < f->ui_count; ++k)
                    if (f->uis[k].ui == id)
                        return r->fail(ENG_ERROR_INVALID_ARGUMENT,
                                       "extract: UI %u is ended and drawn in one packet (UI list %u)", id, k);
            }
            if (EngResult x = r->extracted(*f)) return x;
            r->m_extracted = true;
            return ENG_OK;
        });
    }

    static EngResult present(void* p, EngPresentInfo* out) noexcept {
        EngResult e;
        T* r = enter(p, e);
        if (!r) return e;
        if (!r->m_extracted) return r->fail(ENG_ERROR_REFUSED, "present: nothing was extracted since the last present");
        if (out && out->struct_size < sizeof(EngPresentInfo))
            return r->fail(ENG_ERROR_INVALID_ARGUMENT, "present: out's struct_size is too small");
        EngPresentInfo info{};
        info.struct_size = sizeof info;
        info.presented = ENG_FALSE;
        e = barrier(r, "present", [&] { return r->presented(info); });
        // The contract: these three did nothing, and the frame still waits;
        // any other result drew it or dropped it.
        if (e != ENG_ERROR_INVALID_ARGUMENT && e != ENG_ERROR_REFUSED && e != ENG_ERROR_WRONG_THREAD)
            r->m_extracted = false;
        if (out) {
            out->presented = info.presented;
            out->gpu_time_ns = info.gpu_time_ns;
        }
        return e;
    }

    static EngResult setWorld(void* p, EngWorld* w) noexcept {
        EngResult e;
        T* r = enter(p, e);
        if (!r) return e;
        return barrier(r, "set_world", [&]() -> EngResult {
            if (!w) return r->fail(ENG_ERROR_INVALID_ARGUMENT, "set_world: world is NULL");
            if (r->m_extracted)
                return r->fail(ENG_ERROR_REFUSED, "set_world: between a present and the next extract only");
            if (w == r->m_world) return ENG_OK;
            if (EngResult x = r->worldChanged(w)) return x;
            r->m_world = w;
            return ENG_OK;
        });
    }

    static const void* queryInterface(void* p, const char* name, uint32_t version) noexcept {
        if (!p || !name || !self(p)->onFrameThread()) return nullptr;
        const void* part = nullptr;
        barrier(self(p), "query_interface", [&] {
            part = self(p)->part(name, version);
            return ENG_OK;
        });
        return part;
    }

    static const EngRendererProvider kTable;
    static_assert((T::kCaps & ENG_RENDERER_CAP_UI) ? T::kMaxUiCount >= 1 : T::kMaxUiCount == 0,
                  "kMaxUiCount: at least 1 with CAP_UI, 0 without (contract 9)");
};

template <class T>
const EngRendererProvider Table<T>::kTable = {
    (uint32_t)sizeof(EngRendererProvider), ENG_RENDERER_CONTRACT_VERSION, T::kName, T::kCaps,
    T::kProfileCount, T::kProfiles,
    create, destroy, lastError, createSurface, resizeSurface, destroySurface, extract, present, queryInterface,
    setWorld, T::kMaxUiCount, 0,
};

template <class T> const EngRendererProvider* table() { return &Table<T>::kTable; }

// An optional part's function: `body(T*)` returns its EngResult, after the
// checks every table function makes (a renderer, its thread, a device not
// lost) and behind the same barrier. `call` names it in a reason.
template <class T, class F> EngResult call(void* p, const char* name, F&& body) noexcept {
    EngResult e;
    T* r = Table<T>::enter(p, e);
    if (!r) return e;
    return barrier(r, name, [&] { return body(r); });
}

}  // namespace rendererkit
