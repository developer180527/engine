// renderer_driver.h says what this is.
#include "runtime/renderer_driver.h"

#include <cstring>

#include "core/debug_draw.h"
#include "runtime/camera_util.h"
#include "runtime/renderer_host.h"
#include "runtime/services/lut_library.h"

RendererDriver::~RendererDriver() { destroy(); }

bool RendererDriver::create(const EngRendererProvider* provider, EngWorld* world, RendererHost& host,
                            std::string& why) {
    if (m_self) {
        why = "a renderer is already made";
        return false;
    }
    if (!provider) {
        why = "no renderer";
        return false;
    }
    EngRendererCreateDesc d{};
    d.struct_size = sizeof d;
    d.contract_version = ENG_RENDERER_CONTRACT_VERSION;
    d.world = world;
    d.host = host.table();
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
}

std::string RendererDriver::lastError() const {
    if (!m_self) return "no renderer";
    std::string s(m_provider->last_error(m_self, nullptr, 0), '\0');
    m_provider->last_error(m_self, s.data(), uint32_t(s.size() + 1));
    return s;
}

EngSurface RendererDriver::createWindow(void* nativeWindow, void* nativeDisplay, uint32_t w, uint32_t h,
                                        std::string& why) {
    if (!m_self) { why = "no renderer"; return 0; }
    EngSurfaceDesc d{};
    d.struct_size = sizeof d;
    d.kind = ENG_SURFACE_WINDOW;
    d.width = w;
    d.height = h;
    d.native_window = nativeWindow;
    d.native_display = nativeDisplay;
    EngSurface s = 0;
    if (m_provider->create_surface(m_self, &d, &s) != ENG_OK) { why = lastError(); return 0; }
    return s;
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

EngResult RendererDriver::resize(EngSurface s, uint32_t w, uint32_t h) {
    return m_self ? m_provider->resize_surface(m_self, s, w, h) : ENG_ERROR_INVALID_ARGUMENT;
}

void RendererDriver::destroySurface(EngSurface s) {
    if (m_self) m_provider->destroy_surface(m_self, s);
}

const void* RendererDriver::part(const char* name, uint32_t version) const {
    return m_self ? m_provider->query_interface(m_self, name, version) : nullptr;
}

bool RendererDriver::primaryView(flecs::world& world, EngSurface surface, LutLibrary& luts,
                                 const std::filesystem::path& projectRoot, RendererHost* host, EngRenderView& out) {
    PrimaryCameraFinder finder;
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
    std::memcpy(out.clear_color, c.clearColor, sizeof out.clear_color);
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
    EngResult r = m_provider->extract(m_self, &p);
    if (r != ENG_OK) { why = lastError(); return r; }
    EngPresentInfo info{};
    info.struct_size = sizeof info;
    r = m_provider->present(m_self, &info);
    if (r != ENG_OK) { why = lastError(); return r; }
    presented = info.presented == ENG_TRUE;
    return ENG_OK;
}
