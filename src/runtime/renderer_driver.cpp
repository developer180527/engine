// renderer_driver.h says what this is.
#include "runtime/renderer_driver.h"

#include <algorithm>
#include <cstring>

#include "core/colour.h"
#include "core/debug_draw.h"
#include "runtime/camera_util.h"
#include "runtime/renderer_host.h"
#include "runtime/services/lut_library.h"
#if ENGINE_WITH_GAME_UI
#include <libgui.h>
#endif

RendererDriver::~RendererDriver() { destroy(); }

bool RendererDriver::create(const EngRendererProvider* provider, EngWorld* world, RendererHost& host,
                            const std::string& configJson, std::string& why) {
    if (m_self) {
        why = "a renderer is already made";
        return false;
    }
    if (!provider) {
        why = "no renderer";
        return false;
    }
    // The table this engine calls: a renderer built for another contract
    // has another table (contract 7 added set_world at its end).
    if (provider->struct_size < sizeof(EngRendererProvider) ||
        provider->contract_version != ENG_RENDERER_CONTRACT_VERSION) {
        why = std::string(provider->name ? provider->name : "the renderer") + ": built for renderer contract " +
              std::to_string(provider->contract_version) + ", and the engine speaks " +
              std::to_string(ENG_RENDERER_CONTRACT_VERSION);
        return false;
    }
    if (provider->reserved || ((provider->caps & ENG_RENDERER_CAP_UI) != 0) != (provider->max_ui_count != 0)) {
        why = std::string(provider->name ? provider->name : "the renderer") +
              ": its table's max_ui_count is " + std::to_string(provider->max_ui_count) +
              ((provider->caps & ENG_RENDERER_CAP_UI) ? " with CAP_UI (at least 1)" : " without CAP_UI (0)") +
              (provider->reserved ? ", or its reserved word is not zero" : "");
        return false;
    }
    EngRendererCreateDesc d{};
    d.struct_size = sizeof d;
    d.contract_version = ENG_RENDERER_CONTRACT_VERSION;
    d.world = world;
    d.host = host.table();
    d.config_json = configJson.empty() ? nullptr : configJson.c_str();
    char reason[512] = {};
    void* self = nullptr;
    if (provider->create(&d, &self, reason, sizeof reason) != ENG_OK || !self) {
        why = std::string(provider->name ? provider->name : "the renderer") + ": " + reason;
        return false;
    }
    m_provider = provider;
    m_self = self;
    m_host = &host;
    return true;
}

void RendererDriver::destroy() {
    if (m_self) m_provider->destroy(m_self);
    m_self = nullptr;
    m_provider = nullptr;
    m_host = nullptr;
    m_surfaceImages.clear();
    m_ended.clear();   // the renderer that kept anything for them is gone
    m_windows.clear();
}

std::string RendererDriver::lastError() const {
    if (!m_self) return "no renderer";
    std::string s(m_provider->last_error(m_self, nullptr, 0), '\0');
    m_provider->last_error(m_self, s.data(), uint32_t(s.size() + 1));
    return s;
}

EngSurface RendererDriver::createWindow(void* nativeWindow, void* nativeDisplay, uint32_t w, uint32_t h,
                                        std::string& why, EngSurfaceFlags flags, EngResult* result) {
    if (result) *result = ENG_ERROR_INVALID_ARGUMENT;
    if (!m_self) { why = "no renderer"; return 0; }
    EngSurfaceDesc d{};
    d.struct_size = sizeof d;
    d.kind = ENG_SURFACE_WINDOW;
    d.width = w;
    d.height = h;
    d.flags = flags;
    d.native_window = nativeWindow;
    d.native_display = nativeDisplay;
    EngSurface s = 0;
    const EngResult e = m_provider->create_surface(m_self, &d, &s);
    if (result) *result = e;
    if (e != ENG_OK) { why = lastError(); return 0; }
    m_windows.push_back(s);
    return s;
}

EngSurface RendererDriver::createGameWindow(void* nativeWindow, void* nativeDisplay, uint32_t w, uint32_t h,
                                            bool wantHdr, bool& hdr, std::string& note, std::string& why) {
    hdr = false;
    note.clear();
    if (!m_self) { why = "no renderer"; return 0; }
    if (wantHdr && !(m_provider->caps & ENG_RENDERER_CAP_HDR_OUTPUT)) {
        note = std::string("the '") + m_provider->name + "' renderer makes no HDR windows";
    } else if (wantHdr) {
        EngResult made = ENG_OK;
        if (EngSurface s = createWindow(nativeWindow, nativeDisplay, w, h, why, ENG_SURFACE_F_HDR, &made)) {
            hdr = true;
            return s;
        }
        if (made != ENG_ERROR_UNSUPPORTED) return 0;   // not about HDR: the SDR window would fail as well
        note = why;
        why.clear();
    }
    return createWindow(nativeWindow, nativeDisplay, w, h, why);
}

EngSurface RendererDriver::createOffscreen(uint32_t w, uint32_t h, std::string& why) {
    if (!m_self) { why = "no renderer"; return 0; }
    EngSurfaceDesc d{};
    d.struct_size = sizeof d;
    d.kind = ENG_SURFACE_OFFSCREEN;
    d.width = w;
    d.height = h;
    EngSurface s = 0;
    if (m_provider->create_surface(m_self, &d, &s) != ENG_OK) { why = lastError(); return 0; }
    return s;
}

EngSurface RendererDriver::createEditorViewport(uint32_t w, uint32_t h, std::string& why) {
    if (!m_self) { why = "no renderer"; return 0; }
    EngSurfaceDesc d{};
    d.struct_size = sizeof d;
    d.kind = ENG_SURFACE_EDITOR_VIEWPORT;
    d.width = w;
    d.height = h;
    EngSurface s = 0;
    if (m_provider->create_surface(m_self, &d, &s) != ENG_OK) { why = lastError(); return 0; }
    return s;
}

EngResult RendererDriver::resize(EngSurface s, uint32_t w, uint32_t h) {
    return m_self ? m_provider->resize_surface(m_self, s, w, h) : ENG_ERROR_INVALID_ARGUMENT;
}

void RendererDriver::destroySurface(EngSurface s) {
    forgetSurfaceImage(s);
    m_windows.erase(std::remove(m_windows.begin(), m_windows.end(), s), m_windows.end());
    if (m_self) m_provider->destroy_surface(m_self, s);
}

EngResult RendererDriver::setWorld(EngWorld* world, std::string& why) {
    if (!m_self) { why = "no renderer"; return ENG_ERROR_INVALID_ARGUMENT; }
    const EngResult r = m_provider->set_world(m_self, world);
    if (r != ENG_OK) why = lastError();
    return r;
}

uint64_t RendererDriver::surfaceImage(EngSurface s) {
    if (!m_self || !s || !(m_provider->caps & ENG_RENDERER_CAP_UI)) return 0;
    if (std::find(m_windows.begin(), m_windows.end(), s) != m_windows.end()) return 0;
    for (const EngUiSurfaceImage& m : m_surfaceImages)
        if (m.surface == s) return m.id;
    m_surfaceImages.push_back({m_nextImage, s, 0});
    return m_nextImage++;   // the UI images' counter: no id is both
}

void RendererDriver::forgetSurfaceImage(EngSurface s) {
    m_surfaceImages.erase(std::remove_if(m_surfaceImages.begin(), m_surfaceImages.end(),
                                         [&](const EngUiSurfaceImage& m) { return m.surface == s; }),
                          m_surfaceImages.end());
}

const void* RendererDriver::part(const char* name, uint32_t version) const {
    return m_self ? m_provider->query_interface(m_self, name, version) : nullptr;
}

bool RendererDriver::primaryView(PrimaryCameraFinder& finder, flecs::world& world, EngSurface surface, LutLibrary& luts,
                                 const std::filesystem::path& projectRoot, RendererHost* host, EngRenderView& out) {
    PrimaryCameraFinder::View v;
    if (!finder.findView(world, v)) return false;
    out = EngRenderView{};
    out.camera = v.entity.id();
    out.surface = surface;
    out.flags = ENG_VIEW_F_CLEAR;
    std::memcpy(out.view, v.view, sizeof out.view);
    const Camera& c = v.camera;
    out.projection = c.projection == ProjectionType::Perspective ? ENG_PROJECTION_PERSPECTIVE
                                                                 : ENG_PROJECTION_ORTHOGRAPHIC;
    out.fov_y_degrees = c.fov;
    out.ortho_height = c.orthoSize * 2.0f;   // orthoSize is half of it (camera_util.h)
    out.near_plane = c.nearPlane;
    out.far_plane = c.farPlane;
    // A camera's clear colour is sRGB-encoded, as the IRenderer path takes it
    // (opaque_pass.cpp); a view's is linear. Copied as it was, 0.1 grey showed
    // as about 0.35 (BUG-0300).
    for (int i = 0; i < 3; ++i) out.clear_color[i] = colour::srgbToLinear(c.clearColor[i]);
    out.clear_color[3] = c.clearColor[3];
    // Colour stage B, as the IRenderer path resolves it. A LUT that resolved
    // (inside the project, readable, display-referred) is handed on by path.
    const DisplayTransform d = resolveDisplayTransform(v.grading, luts, projectRoot);
    if (d.lut && host && v.grading) {
        const std::string path = (projectRoot / std::filesystem::path(v.grading->lutPath).lexically_normal())
                                     .generic_string();
        const EngRendererHost* t = host->table();
        EngAsset lut = 0;
        if (t->find_asset(t->user, ENG_ASSET_KIND_OTHER, path.c_str(), &lut) == ENG_OK) out.grade_lut = lut;
    }
    out.exposure = d.exposure;
    out.tone_mapper = d.toneMapper == display::ToneMapper::None ? ENG_TONE_MAPPER_NONE : ENG_TONE_MAPPER_PBR_NEUTRAL;
    return true;
}

EngResult RendererDriver::frame(const EngRenderView* views, uint32_t viewCount, const Frame& f, bool& presented,
                                std::string& why) {
    presented = false;
    if (!m_self) { why = "no renderer"; return ENG_ERROR_INVALID_ARGUMENT; }
    EngFramePacket p{};
    p.struct_size = sizeof p;
    p.frame_index = f.index;
    p.time_seconds = f.time;
    p.interpolation_alpha = f.alpha;
    p.view_count = viewCount;
    p.views = views;
    m_lines.clear();
    if (f.debug && (m_provider->caps & ENG_RENDERER_CAP_DEBUG_DRAW)) {
        const auto& vs = f.debug->vertices();
        m_lines.reserve(vs.size() / 2);
        for (size_t i = 0; i + 1 < vs.size(); i += 2) {
            const dbg::DebugVertex &a = vs[i], &b = vs[i + 1];
            m_lines.push_back({{a.x, a.y, a.z}, {b.x, b.y, b.z},
                               {a.color.r / 255.0f, a.color.g / 255.0f, a.color.b / 255.0f}, 0});
        }
    }
    p.debug_lines = m_lines.data();
    p.debug_line_count = uint32_t(m_lines.size());
    const std::vector<EngAsset>& reloaded = m_host->take();
    p.reloaded_assets = reloaded.data();
    p.reloaded_asset_count = uint32_t(reloaded.size());
    if (f.uiCount && !f.uis) {
        m_queued.clear();
        why = "frame: uiCount is not zero and uis is NULL";
        return ENG_ERROR_INVALID_ARGUMENT;
    }
    if (m_provider->caps & ENG_RENDERER_CAP_UI) {
        m_lists.clear();
        if (f.uiCount) m_lists.assign(f.uis, f.uis + f.uiCount);
        for (const Queued& q : m_queued) {
            uint32_t id = 0;
            for (const auto& [ui, n] : m_uiIds)
                if (ui == q.ui) id = n;
            if (!id) {
                id = m_nextUiId++;
                m_uiIds.push_back({q.ui, id});
            }
            EngUiDrawList l;
            if (uiDrawList(q.ui, q.surface, id, l, q.ownBackground)) m_lists.push_back(l);
        }
        // A UI over a surface another shows draws first, so it is in that
        // picture this frame (a game's UI over the Game View, which the
        // editor's UI shows). The order is otherwise kept.
        if (!m_surfaceImages.empty())
            std::stable_partition(m_lists.begin(), m_lists.end(), [&](const EngUiDrawList& l) {
                for (const EngUiSurfaceImage& m : m_surfaceImages)
                    if (m.surface == l.surface) return true;
                return false;
            });
        p.uis = m_lists.data();
        p.ui_count = uint32_t(m_lists.size());
        m_imageList.clear();
        for (const UiImage& m : m_images) m_imageList.push_back({m.id, m.rgba.data(), m.w, m.h});
        p.ui_images = m_imageList.data();
        p.ui_image_count = uint32_t(m_imageList.size());
        p.ui_surface_images = m_surfaceImages.data();
        p.ui_surface_image_count = uint32_t(m_surfaceImages.size());
    }
    m_queued.clear();   // taken into the packet, or not drawn by this renderer
    p.ended_uis = m_ended.data();
    p.ended_ui_count = uint32_t(m_ended.size());
    m_host->setExtracting(true);
    EngResult r = m_provider->extract(m_self, &p);
    m_host->setExtracting(false);
    if (r != ENG_OK) {
        m_host->untake();   // the renderer never read what changed: told again next frame
        why = lastError();   // and the ended UIs stay listed for the next
        return r;
    }
    m_ended.clear();   // taken
    EngPresentInfo info{};
    info.struct_size = sizeof info;
    r = m_provider->present(m_self, &info);
    if (r != ENG_OK) { why = lastError(); return r; }
    presented = info.presented == ENG_TRUE;
    return ENG_OK;
}

uint64_t RendererDriver::createUiImage(uint32_t width, uint32_t height, const void* rgba8) {
    if (!width || !height || !rgba8 || width > 16384 || height > 16384) return 0;
    const auto* b = static_cast<const uint8_t*>(rgba8);
    m_images.push_back({m_nextImage, width, height, std::vector<uint8_t>(b, b + size_t(width) * height * 4u)});
    return m_nextImage++;   // never reused: the contract's rule
}

void RendererDriver::submitUi(LibguiUi* ui, EngSurface surface, bool ownBackground) {
    if (ui && surface) m_queued.push_back({ui, surface, ownBackground});
}

void RendererDriver::forgetUi(LibguiUi* ui) {
    m_queued.erase(std::remove_if(m_queued.begin(), m_queued.end(), [&](const Queued& q) { return q.ui == ui; }),
                   m_queued.end());
    // A UI the renderer was handed ends there too, at the next packet: what it
    // keeps for it (atlases) goes then, and not before (contract 8).
    for (auto it = m_uiIds.begin(); it != m_uiIds.end();)
        if (it->first == ui) {
            m_ended.push_back(it->second);
            it = m_uiIds.erase(it);
        } else {
            ++it;
        }
}

void RendererDriver::destroyUiImage(uint64_t image) {
    for (size_t i = 0; i < m_images.size(); ++i)
        if (m_images[i].id == image) {
            m_images.erase(m_images.begin() + ptrdiff_t(i));
            return;
        }
}

#if ENGINE_WITH_GAME_UI
// The packet's UI arrays are libgui's, byte for byte (eng_renderer.h).
static_assert(sizeof(EngUiBatch) == sizeof(LibguiBatch) && sizeof(EngUiChunk) == sizeof(LibguiMeshChunk) &&
              sizeof(EngUiAtlasPage) == sizeof(LibguiAtlasPage));

bool RendererDriver::prepareUi(LibguiUi* ui) {
    if (!ui) return false;
    libgui_enable_mesh(ui, 1);
    libgui_set_mesh_limits(ui, 16384, 0);   // well inside the contract's 65536 and a transient buffer
    return true;
}

bool RendererDriver::uiDrawList(LibguiUi* ui, EngSurface surface, uint32_t id, EngUiDrawList& out,
                                bool ownBackground) {
    if (!ui) return false;
    out = EngUiDrawList{};
    out.surface = surface;
    out.ui = id;
    out.libgui_contract = libgui_contract_version();
    out.vertex_stride = uint32_t(libgui_vertex_stride());
    LibguiGlobals g{};
    libgui_frame_globals(ui, &g);
    out.width = g.screen_width;
    out.height = g.screen_height;
    out.scale = g.scale;
    uint64_t vc = 0, ic = 0, bc = 0, cc = 0, pc = 0;
    out.vertices = libgui_mesh_vertices(ui, &vc);
    out.indices = libgui_mesh_indices(ui, &ic);
    out.batches = reinterpret_cast<const EngUiBatch*>(libgui_mesh_batches(ui, &bc));
    out.chunks = reinterpret_cast<const EngUiChunk*>(libgui_mesh_chunks(ui, &cc));
    out.atlas_pages = reinterpret_cast<const EngUiAtlasPage*>(libgui_frame_atlas_pages(ui, &pc));
    out.vertex_count = uint32_t(out.vertices ? vc : 0);
    out.index_count = uint32_t(out.indices ? ic : 0);
    out.batch_count = uint32_t(out.batches ? bc : 0);
    out.chunk_count = uint32_t(out.chunks ? cc : 0);
    out.atlas_page_count = uint32_t(out.atlas_pages ? pc : 0);
    out.clear_color[3] = 1.0f;
    if (ownBackground) {
        LibguiColor c{};
        libgui_frame_clear_color(ui, &c);
        auto unit = [](float v) { return v >= 0.0f && v <= 1.0f ? v : (v > 1.0f ? 1.0f : 0.0f); };   // NaN: 0
        out.clear_color[0] = unit(c.r);
        out.clear_color[1] = unit(c.g);
        out.clear_color[2] = unit(c.b);
    }
    return true;
}
#else
bool RendererDriver::prepareUi(LibguiUi*) { return false; }
bool RendererDriver::uiDrawList(LibguiUi*, EngSurface, uint32_t, EngUiDrawList&, bool) { return false; }
#endif
