// ── The renderer conformance suite: renderer_conformance.h ───────────────
// Sections, in order (each is a rule from include/eng/eng_renderer.h):
//   1. the table           version, name, caps, every function present
//   2. the manifest        the table agrees with the renderer's provider.json
//   3. create              bad descs refused with a reason; a version mismatch named
//   4. threads             a call off the frame thread is WRONG_THREAD
//   5. surfaces            kinds by caps, argument checks, staleness, no reuse
//   6. the frame           extract then present, once each; bad packets refused
//   7. read-only           thirty frames leave the world's bytes as they were
//   8. optional parts      by name and version only, and each well-formed
//   9. errors              last_error's length and truncation
//  10. assets              every acquire released by destroy
#include "renderer_conformance.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <set>
#include <memory>
#include <string>
#include <thread>
#include <vector>

namespace {

int g_failures = 0;
bool g_verbose = true;

#define CHECK(cond, ...)                                                   \
    do {                                                                   \
        const bool ok_ = (cond);                                           \
        if (!ok_) ++g_failures;                                            \
        if (!ok_ || g_verbose) {                                           \
            std::printf(ok_ ? "  ok    " : "  FAIL  ");                    \
            std::printf(__VA_ARGS__);                                      \
            std::printf("\n");                                             \
        }                                                                  \
    } while (0)

const EngRendererProvider* P = nullptr;

std::string lastError(void* self) {
    char buf[512];
    P->last_error(self, buf, sizeof buf);
    return buf;
}

// ── The host: a few assets, every acquire counted ──
struct FakeHost {
    EngRendererHost host{};
    int outstanding = 0;     // acquired and not yet released
    int acquires = 0;
    uint32_t revision = 1;
    bool deleted = false;
    std::vector<unsigned char> mesh = std::vector<unsigned char>(64, 0x5a);
};
// The host's assets: past the engine's built-in meshes' ids, which a renderer
// draws as its own and never acquires.
constexpr EngAsset kMeshAsset = 1000;      // bytes no renderer can read
constexpr EngAsset kLoadingAsset = 1001;   // still loading, every time

EngResult acquireAsset(void* user, EngAsset a, EngAssetBytes* out) {
    auto* h = static_cast<FakeHost*>(user);
    if (!out || out->struct_size < sizeof(EngAssetBytes)) return ENG_ERROR_INVALID_ARGUMENT;
    if (a == kLoadingAsset) return ENG_NOT_READY;
    if (a != kMeshAsset || h->deleted) return ENG_ERROR_NOT_FOUND;
    out->kind = ENG_ASSET_KIND_MESH;
    out->size = h->mesh.size();
    out->bytes = h->mesh.data();
    out->revision = h->revision;
    out->profile = P->cook_profile_count ? P->cook_profiles[0] : "";
    out->name = "conformance/triangle.mesh";
    ++h->outstanding;
    ++h->acquires;
    return ENG_OK;
}
void releaseAsset(void* user, EngAsset a) {
    if (a == kMeshAsset) --static_cast<FakeHost*>(user)->outstanding;
}
// No entity of the suite's has a pose: a skinned mesh is drawn in its bind pose.
EngResult getPose(void*, EngEntity, const float** matrices, uint32_t* bones) {
    if (matrices) *matrices = nullptr;
    if (bones) *bones = 0;
    return ENG_ERROR_NOT_FOUND;
}

EngResult findAsset(void*, EngAssetKind, const char* path, EngAsset* out) {
    if (!path || !out) return ENG_ERROR_INVALID_ARGUMENT;
    return ENG_ERROR_NOT_FOUND;   // the suite's one mesh names nothing
}

// An asset's id names its kind (eng_renderer.h); a mesh's is its own id.
static_assert(ENG_ASSET(ENG_ASSET_KIND_MESH, 7) == 7, "a mesh's asset id is its own");
static_assert(ENG_ASSET_KIND_OF(ENG_ASSET(ENG_ASSET_KIND_TEXTURE, 7)) == ENG_ASSET_KIND_TEXTURE &&
              ENG_ASSET_ID_OF(ENG_ASSET(ENG_ASSET_KIND_TEXTURE, 7)) == 7 &&
              ENG_ASSET(ENG_ASSET_KIND_TEXTURE, 7) != ENG_ASSET(ENG_ASSET_KIND_MATERIAL, 7),
              "the same id of two kinds is two assets");

EngRendererCreateDesc goodDesc(EngWorld* w, const EngRendererHost* h) {
    EngRendererCreateDesc d{};
    d.struct_size = sizeof d;
    d.contract_version = ENG_RENDERER_CONTRACT_VERSION;
    d.world = w;
    d.host = h;
    return d;
}

EngSurfaceDesc offscreen(uint32_t w = 64, uint32_t h = 32) {
    EngSurfaceDesc d{};
    d.struct_size = sizeof d;
    d.kind = ENG_SURFACE_OFFSCREEN;
    d.width = w;
    d.height = h;
    return d;
}

EngRenderView viewOf(EngSurface s, EngEntity camera) {
    EngRenderView v{};
    v.camera = camera;
    v.surface = s;
    v.flags = ENG_VIEW_F_CLEAR;
    for (int i = 0; i < 16; ++i) v.view[i] = (i % 5 == 0) ? 1.0f : 0.0f;
    v.view[14] = -5.0f;
    v.projection = ENG_PROJECTION_PERSPECTIVE;
    v.fov_y_degrees = 60;
    v.ortho_height = 10;
    v.near_plane = 0.1f;
    v.far_plane = 100;
    v.clear_color[3] = 1;
    v.exposure = 1;
    v.tone_mapper = ENG_TONE_MAPPER_PBR_NEUTRAL;
    return v;
}

EngFramePacket packetOf(const EngRenderView* views, uint32_t n, uint64_t frame) {
    EngFramePacket f{};
    f.struct_size = sizeof f;
    f.view_count = n;
    f.views = views;
    f.frame_index = frame;
    f.time_seconds = (double)frame / 60.0;
    f.interpolation_alpha = 0.5f;
    return f;
}

// ── The world's bytes, through the C API ──
struct Snapshot {
    std::vector<std::vector<unsigned char>> bytes;
    uint64_t entities = 0;
    uint64_t hash = 0;
    bool operator==(const Snapshot& o) const { return bytes == o.bytes && entities == o.entities && hash == o.hash; }
};
struct Content {
    std::vector<EngEntity> entities;
    std::vector<std::pair<EngComponent, uint32_t>> components;   // id, size
    EngComponent transform = 0;
    EngEntity camera = 0;
};

uint64_t countWith(EngWorld* w, EngComponent c) {
    EngQueryTerm t{};
    t.component = c;
    t.access = ENG_ACCESS_WITH;
    EngQueryDesc qd{};
    qd.struct_size = sizeof qd;
    qd.term_count = 1;
    qd.terms = &t;
    EngQuery q = 0;
    if (engCreateQuery(w, &qd, &q) != ENG_OK) return ~0ull;
    uint64_t n = 0;
    EngQueryIter* it = nullptr;
    if (engQueryBegin(w, q, &it) == ENG_OK) {
        EngQueryBatch b{};
        b.struct_size = sizeof b;
        while (engQueryNext(it, &b)) n += b.count;
        engQueryEnd(it);
    }
    engDestroyQuery(w, q);
    return n;
}

Snapshot snapshot(const RendererConformance& c, const Content& k) {
    Snapshot s;
    for (EngEntity e : k.entities)
        for (auto [comp, size] : k.components) {
            std::vector<unsigned char> b(size + 1, 0);
            if (engHasComponent(c.world, e, comp)) {
                b[size] = 1;
                engGetComponent(c.world, e, comp, b.data(), size);
            }
            s.bytes.push_back(std::move(b));
        }
    s.entities = countWith(c.world, k.transform);
    if (c.hash_world) s.hash = c.hash_world(c.hash_user);
    return s;
}

struct Marker { float value[4]; uint32_t count; uint32_t reserved; };

Content addContent(EngWorld* w) {
    Content k;
    const char* names[] = {"core.Transform", "core.Camera", "core.MeshRenderer", "core.Light"};
    const uint32_t sizes[] = {sizeof(EngTransform), sizeof(EngCamera), sizeof(EngMeshRenderer), sizeof(EngLight)};
    EngComponent ids[4] = {};
    for (int i = 0; i < 4; ++i) {
        ids[i] = engFindComponent(w, names[i]);
        if (ids[i]) k.components.push_back({ids[i], sizes[i]});
    }
    k.transform = ids[0];
    static const EngFieldDesc fields[] = {{"value", ENG_FIELD_VEC4, 0, 1, 0}, {"count", ENG_FIELD_U32, 16, 1, 0}};
    EngComponentDesc cd{};
    cd.struct_size = sizeof cd;
    cd.name = "conformance.Marker";
    cd.size = sizeof(Marker);
    cd.align = alignof(Marker);
    cd.fields = fields;
    cd.field_count = 2;
    EngComponent marker = 0;
    if (engRegisterComponent(w, &cd, &marker) == ENG_OK) k.components.push_back({marker, (uint32_t)sizeof(Marker)});

    auto make = [&](const char* name, float x) {
        EngEntity e = 0;
        engCreateEntity(w, name, &e);
        EngTransform t{{x, 1, 0}, {0, 0, 0, 1}, {1, 1, 1}};
        if (ids[0]) engAddComponent(w, e, ids[0], &t, sizeof t);
        k.entities.push_back(e);
        return e;
    };
    k.camera = make("conformance.camera", 0);
    if (ids[1]) engAddComponent(w, k.camera, ids[1], nullptr, 0);
    for (int i = 0; i < 3; ++i) {
        EngEntity e = make("conformance.mesh", (float)i * 2);
        // The first draws the host's mesh, bytes no renderer can read (64 of
        // 0x5a), reloaded and deleted in 6c; the second one still loading.
        // Read, refused, asked again, and frames go on.
        EngMeshRenderer mr{i == 0 ? kMeshAsset : i == 1 ? kLoadingAsset : 0u, 0};
        if (ids[2]) engAddComponent(w, e, ids[2], &mr, sizeof mr);
        Marker m{{(float)i, 2, 3, 4}, (uint32_t)i, 0};
        if (marker) engAddComponent(w, e, marker, &m, sizeof m);
    }
    EngEntity light = make("conformance.light", -3);
    if (ids[3]) engAddComponent(w, light, ids[3], nullptr, 0);
    return k;
}

bool hasCap(EngRendererCaps c) { return (P->caps & c) != 0; }

// ── 1. The table ──
void checkTable() {
    std::printf("1. the table\n");
    CHECK(P->struct_size >= sizeof(EngRendererProvider), "struct_size %u covers this version's %zu", P->struct_size,
          sizeof(EngRendererProvider));
    CHECK(P->contract_version == ENG_RENDERER_CONTRACT_VERSION, "built for contract %u (this header: %u)",
          P->contract_version, ENG_RENDERER_CONTRACT_VERSION);
    CHECK(P->name && *P->name, "it has a name (%s)", P->name ? P->name : "NULL");
    const EngRendererCaps known = ENG_RENDERER_CAP_WINDOW | ENG_RENDERER_CAP_HEADLESS | ENG_RENDERER_CAP_EDITOR |
                                  ENG_RENDERER_CAP_HDR_OUTPUT | ENG_RENDERER_CAP_DEBUG_DRAW | ENG_RENDERER_CAP_UI |
                                  ENG_RENDERER_CAP_SURFACE_TEXTURE;
    CHECK((P->caps & ~known) == 0, "no unknown capability bits (0x%x)", P->caps);
    CHECK(hasCap(ENG_RENDERER_CAP_UI) ? P->max_ui_count >= 1 : P->max_ui_count == 0,
          "max_ui_count %u: at least 1 with CAP_UI, 0 without", P->max_ui_count);
    CHECK(P->reserved == 0, "the table's reserved word is zero");
    CHECK(hasCap(ENG_RENDERER_CAP_WINDOW | ENG_RENDERER_CAP_HEADLESS),
          "it draws somewhere: WINDOW or HEADLESS (so offscreen surfaces work)");
    CHECK(!hasCap(ENG_RENDERER_CAP_HDR_OUTPUT) || hasCap(ENG_RENDERER_CAP_WINDOW), "HDR output only with windows");
    bool profiles = (P->cook_profile_count == 0) == (P->cook_profiles == nullptr);
    for (uint32_t i = 0; profiles && i < P->cook_profile_count; ++i) profiles = P->cook_profiles[i] && *P->cook_profiles[i];
    CHECK(profiles, "%u cook profile(s), each named", P->cook_profile_count);
    CHECK(P->create && P->destroy && P->last_error && P->create_surface && P->resize_surface && P->destroy_surface &&
              P->extract && P->present && P->query_interface && P->set_world,
          "every function is present");
}

// ── 2. The manifest ──
bool contains(const nlohmann::json& j, const char* key, const char* value) {
    if (!j.contains(key) || !j[key].is_array()) return false;
    for (auto& v : j[key])
        if (v.is_string() && v.get<std::string>() == value) return true;
    return false;
}
void checkManifest(const char* path) {
    std::printf("2. the manifest (%s)\n", path ? path : "none given");
    std::ifstream f(path ? path : "");
    nlohmann::json m = nlohmann::json::parse(f, nullptr, false);
    CHECK(!m.is_discarded() && m.is_object(), "it reads as JSON");
    if (m.is_discarded() || !m.is_object()) return;
    CHECK(m.value("kind", "") == "renderer" && m.value("contract", "") == "renderer",
          "kind and contract are 'renderer' (%s, %s)", m.value("kind", "?").c_str(), m.value("contract", "?").c_str());
    CHECK(m.value("name", "") == P->name, "the same name: table '%s', manifest '%s'", P->name, m.value("name", "?").c_str());
    if (contains(m, "flavours", "server"))
        CHECK(hasCap(ENG_RENDERER_CAP_HEADLESS), "built for servers, so HEADLESS");
    if (contains(m, "needs", "display"))
        CHECK(hasCap(ENG_RENDERER_CAP_WINDOW), "it needs a display, so it draws into windows (WINDOW)");
    CHECK(contains(m, "capabilities", "editor") == hasCap(ENG_RENDERER_CAP_EDITOR),
          "the editor runs on it in both or neither (manifest capability 'editor', CAP_EDITOR)");
    std::set<std::string> want, have;
    if (m.contains("cook_profiles"))
        for (auto& v : m["cook_profiles"]) want.insert(v.get<std::string>());
    for (uint32_t i = 0; i < P->cook_profile_count; ++i) have.insert(P->cook_profiles[i]);
    CHECK(want == have, "the same cook profiles (%zu in the manifest, %zu in the table)", want.size(), have.size());
}

// ── 3. Create ──
void* checkCreate(EngWorld* w, const EngRendererHost* host) {
    std::printf("3. create\n");
    char reason[256];
    void* self = reinterpret_cast<void*>(0x1);
    EngResult r = P->create(nullptr, &self, reason, sizeof reason);
    CHECK(r == ENG_ERROR_INVALID_ARGUMENT && self == nullptr && *reason, "a NULL desc: INVALID_ARGUMENT, no object, and why (%s)", reason);

    EngRendererCreateDesc d = goodDesc(w, host);
    d.struct_size = 0;
    self = reinterpret_cast<void*>(0x1);
    r = P->create(&d, &self, reason, sizeof reason);
    CHECK(r == ENG_ERROR_INVALID_ARGUMENT && self == nullptr && *reason, "struct_size 0: INVALID_ARGUMENT (%s)", reason);

    d = goodDesc(w, host);
    d.contract_version = ENG_RENDERER_CONTRACT_VERSION + 1;
    r = P->create(&d, &self, reason, sizeof reason);
    char theirs[16], ours[16];
    std::snprintf(theirs, sizeof theirs, "%u", ENG_RENDERER_CONTRACT_VERSION + 1);
    std::snprintf(ours, sizeof ours, "%u", ENG_RENDERER_CONTRACT_VERSION);
    CHECK(r == ENG_ERROR_ABI_MISMATCH && self == nullptr && std::strstr(reason, theirs) && std::strstr(reason, ours),
          "another contract version: ABI_MISMATCH, naming both (%s)", reason);

    d = goodDesc(nullptr, host);
    r = P->create(&d, &self, reason, sizeof reason);
    CHECK(r == ENG_ERROR_INVALID_ARGUMENT && self == nullptr, "no world: INVALID_ARGUMENT (%s)", reason);
    d = goodDesc(w, nullptr);
    r = P->create(&d, &self, reason, sizeof reason);
    CHECK(r == ENG_ERROR_INVALID_ARGUMENT && self == nullptr, "no host: INVALID_ARGUMENT (%s)", reason);
    EngRendererHost noFind = *host;
    noFind.find_asset = nullptr;
    d = goodDesc(w, &noFind);
    r = P->create(&d, &self, reason, sizeof reason);
    CHECK(r == ENG_ERROR_INVALID_ARGUMENT && self == nullptr, "a host without find_asset: INVALID_ARGUMENT (%s)", reason);
    EngRendererHost noPose = *host;
    noPose.get_pose = nullptr;
    d = goodDesc(w, &noPose);
    r = P->create(&d, &self, reason, sizeof reason);
    CHECK(r == ENG_ERROR_INVALID_ARGUMENT && self == nullptr, "a host without get_pose: INVALID_ARGUMENT (%s)", reason);

    char tiny[8];
    std::memset(tiny, 'x', sizeof tiny);
    d = goodDesc(w, host);
    d.contract_version = 0;
    P->create(&d, &self, tiny, sizeof tiny);
    CHECK(tiny[sizeof tiny - 1] == '\0' && std::strlen(tiny) == sizeof tiny - 1, "a reason is cut to its capacity, terminated");
    CHECK(P->create(&d, &self, nullptr, 0) != ENG_OK && self == nullptr, "a reason buffer may be NULL");

    d = goodDesc(w, host);
    {   // the desc and its strings last for the call only
        std::string cache = ".", config = "{}";
        EngRendererCreateDesc gone = d;
        gone.cache_dir = cache.c_str();
        gone.config_json = config.c_str();
        r = P->create(&gone, &self, reason, sizeof reason);
        std::memset(&gone, 0xee, sizeof gone);
        cache.assign(cache.size(), '#');
        config.assign(config.size(), '#');
    }
    CHECK(r == ENG_OK && self != nullptr, "a good desc: OK (%s)", r == ENG_OK ? "made" : reason);
    if (self) CHECK(lastError(self).empty(), "and no error yet");
    return r == ENG_OK ? self : nullptr;
}

// ── 4. Threads ──
void checkThreads(void* self) {
    std::printf("4. threads\n");
    EngResult a = ENG_OK, b = ENG_OK, c = ENG_OK;
    std::thread t([&] {
        EngSurfaceDesc d = offscreen();
        EngSurface s = 0;
        a = P->create_surface(self, &d, &s);
        EngFramePacket f = packetOf(nullptr, 0, 1);
        b = P->extract(self, &f);
        c = P->present(self, nullptr);
    });
    t.join();
    CHECK(a == ENG_ERROR_WRONG_THREAD && b == ENG_ERROR_WRONG_THREAD && c == ENG_ERROR_WRONG_THREAD,
          "create_surface, extract and present off the frame thread: WRONG_THREAD (%d %d %d)", a, b, c);
    CHECK(lastError(self).empty(), "and it wrote no reason the frame thread could be reading ('%s')", lastError(self).c_str());
    P->present(self, nullptr);   // REFUSED: a reason
    const std::string reason = lastError(self);
    uint32_t n = 9;
    const void* part = self;
    EngSurfaceDesc sd = offscreen();
    EngSurface s = 0;
    P->create_surface(self, &sd, &s);
    std::thread other([&] {
        char buf[8] = "x";
        n = P->last_error(self, buf, sizeof buf);
        if (buf[0]) n = 9;
        part = P->query_interface(self, ENG_RENDERER_STATS, 1);
        P->destroy_surface(self, s);
        P->destroy(self);
    });
    other.join();
    CHECK(n == 0 && part == nullptr, "off it, last_error is empty and query_interface NULL");
    CHECK(!reason.empty() && lastError(self) == reason && P->resize_surface(self, s, 8, 8) == ENG_OK,
          "and destroy and destroy_surface did nothing");
    P->destroy_surface(self, s);
    EngFramePacket f = packetOf(nullptr, 0, 1);
    CHECK(P->extract(self, &f) == ENG_OK && P->present(self, nullptr) == ENG_OK,
          "the refused extract did not count: the frame thread extracts and presents");
}

// ── 5. Surfaces ──
EngSurface checkSurfaces(const RendererConformance& c, void* self) {
    std::printf("5. surfaces\n");
    EngSurface s = 0;
    EngSurfaceDesc d = offscreen();
    CHECK(P->create_surface(self, &d, &s) == ENG_OK && s != 0, "an offscreen surface (%u)", s);
    EngSurface s2 = 0;
    CHECK(P->create_surface(self, &d, &s2) == ENG_OK && s2 != 0 && s2 != s, "a second one, its own (%u)", s2);

    auto refused = [&](EngSurfaceDesc bad, EngResult want, const char* what) {
        EngSurface out = 77;
        const EngResult r = P->create_surface(self, &bad, &out);
        CHECK(r == want && out == 0 && !lastError(self).empty(), "%s: %d, no surface, and why (%s)", what, r, lastError(self).c_str());
    };
    EngSurfaceDesc bad = offscreen(0, 32);
    refused(bad, ENG_ERROR_INVALID_ARGUMENT, "width 0");
    bad = offscreen();
    bad.struct_size = 4;
    refused(bad, ENG_ERROR_INVALID_ARGUMENT, "struct_size too small");
    bad = offscreen();
    bad.flags = 1u << 31;
    refused(bad, ENG_ERROR_INVALID_ARGUMENT, "an unknown flag");
    bad = offscreen();
    bad.reserved = 1;
    refused(bad, ENG_ERROR_INVALID_ARGUMENT, "reserved not zero");
    bad = offscreen();
    bad.native_window = &bad;
    refused(bad, ENG_ERROR_INVALID_ARGUMENT, "a native window on an offscreen surface");
    bad = offscreen();
    bad.kind = 9;
    refused(bad, ENG_ERROR_INVALID_ARGUMENT, "kind 9");
    bad = offscreen();
    bad.flags = ENG_SURFACE_F_HDR;
    refused(bad, ENG_ERROR_INVALID_ARGUMENT, "HDR on an offscreen surface (windows only)");
    if (hasCap(ENG_RENDERER_CAP_WINDOW) && !hasCap(ENG_RENDERER_CAP_HDR_OUTPUT)) {
        bad = offscreen();
        bad.kind = ENG_SURFACE_WINDOW;
        bad.flags = ENG_SURFACE_F_HDR;
        bad.native_window = &bad;   // refused before it is ever looked at
        refused(bad, ENG_ERROR_UNSUPPORTED, "an HDR window, without CAP_HDR_OUTPUT");
    }

    EngSurfaceDesc ed = offscreen();
    ed.kind = ENG_SURFACE_EDITOR_VIEWPORT;
    if (!hasCap(ENG_RENDERER_CAP_EDITOR)) refused(ed, ENG_ERROR_UNSUPPORTED, "an editor viewport, without CAP_EDITOR");
    else {
        EngSurface v = 0;
        CHECK(P->create_surface(self, &ed, &v) == ENG_OK && v, "an editor viewport, with CAP_EDITOR");
        P->destroy_surface(self, v);
    }
    EngSurfaceDesc wd = offscreen();
    wd.kind = ENG_SURFACE_WINDOW;
    if (!hasCap(ENG_RENDERER_CAP_WINDOW)) {
        wd.native_window = &wd;
        refused(wd, ENG_ERROR_UNSUPPORTED, "a window, without CAP_WINDOW");
    } else {
        refused(wd, ENG_ERROR_INVALID_ARGUMENT, "a window surface with no native window");
        if (c.native_window) {
            wd.native_window = c.native_window;
            wd.native_display = c.native_display;
            EngSurface v = 0;
            CHECK(P->create_surface(self, &wd, &v) == ENG_OK && v, "a window surface on the given window");
            P->destroy_surface(self, v);
        } else if (g_verbose) {
            std::printf("  skip  a real window surface: no window given\n");
        }
    }

    CHECK(P->resize_surface(self, s2, 128, 128) == ENG_OK, "resized");
    CHECK(P->resize_surface(self, s2, 0, 128) == ENG_ERROR_INVALID_ARGUMENT, "resized to 0: INVALID_ARGUMENT");
    P->destroy_surface(self, s2);
    CHECK(P->resize_surface(self, s2, 64, 64) == ENG_ERROR_STALE_HANDLE, "destroyed, then resized: STALE_HANDLE");
    P->destroy_surface(self, s2);   // twice: nothing happens
    CHECK(P->resize_surface(self, 0, 64, 64) != ENG_OK, "surface 0 is never one");

    std::set<EngSurface> seen = {s, s2};
    bool reused = false;
    for (int i = 0; i < 64; ++i) {
        EngSurface n = 0;
        P->create_surface(self, &d, &n);
        reused = reused || !seen.insert(n).second;
        P->destroy_surface(self, n);
    }
    CHECK(!reused, "64 made and destroyed: no value used twice");
    return s;
}

// ── 6. The frame ──
void checkFrame(void* self, EngSurface s, EngEntity camera) {
    std::printf("6. the frame\n");
    CHECK(P->present(self, nullptr) == ENG_ERROR_REFUSED, "present with nothing extracted: REFUSED (%s)", lastError(self).c_str());
    EngRenderView v = viewOf(s, camera);
    EngFramePacket f = packetOf(&v, 1, 2);
    CHECK(P->extract(self, &f) == ENG_OK, "extract");
    CHECK(P->extract(self, &f) == ENG_ERROR_REFUSED, "extract again before present: REFUSED");
    EngPresentInfo info{};
    info.struct_size = sizeof info;
    info.presented = 7;
    CHECK(P->present(self, &info) == ENG_OK, "present");
    CHECK(info.presented == ENG_FALSE, "an offscreen-only frame never reached a window: presented is false");
    CHECK(P->present(self, nullptr) == ENG_ERROR_REFUSED, "present again: REFUSED");

    auto refused = [&](EngFramePacket bad, const char* what) {
        const EngResult r = P->extract(self, &bad);
        CHECK(r == ENG_ERROR_INVALID_ARGUMENT || r == ENG_ERROR_STALE_HANDLE, "%s: refused (%d, %s)", what, r,
              lastError(self).c_str());
    };
    CHECK(P->extract(self, nullptr) == ENG_ERROR_INVALID_ARGUMENT, "a NULL packet: INVALID_ARGUMENT");
    EngFramePacket bad = f;
    bad.struct_size = 8;
    refused(bad, "struct_size too small");
    bad = f;
    bad.reserved = 1;
    refused(bad, "the packet's reserved word");
    bad = f;
    bad.views = nullptr;
    refused(bad, "one view, and views NULL");
    bad = f;
    bad.debug_line_count = 2;
    refused(bad, "two debug lines, and the array NULL");
    EngRenderView bv = v;
    bad = packetOf(&bv, 1, 3);
    bv.flags = 1u << 20;
    refused(bad, "a view's unknown flag");
    bv = v;
    bv.reserved[2] = 1;
    refused(bad, "a view's reserved word");
    bv = v;
    bv.output_headroom = -1.0f;
    refused(bad, "a negative output headroom");
    bv = v;
    bv.output_headroom = std::nanf("");
    refused(bad, "a NaN output headroom");
    bv = v;
    bv.projection = 7;
    refused(bad, "projection 7");
    bv = v;
    bv.tone_mapper = 9;
    refused(bad, "tone mapper 9");
    bv = v;
    bv.viewport[0] = 60;
    bv.viewport[1] = 0;
    bv.viewport[2] = 10;
    bv.viewport[3] = 10;
    refused(bad, "a viewport past the surface's edge");
    bv = v;
    bv.surface = 0;
    refused(bad, "surface 0");
    EngDebugLine line{{0, 0, 0}, {1, 1, 1}, {1, 0, 0}, 1};
    bad = f;
    bad.debug_lines = &line;
    bad.debug_line_count = 1;
    refused(bad, "a debug line's reserved word");
    {   // UI draw lists (contract 3): checked by every renderer, drawn by one with CAP_UI.
        const float verts[4 * 4] = {};
        const uint32_t idx[6] = {0, 1, 2, 2, 1, 3};
        EngUiBatch batch{0, 0, 0, 6, 0};
        EngUiChunk chunk{0, 4, 0, 6, 0, 1};
        EngUiDrawList u{};
        u.surface = v.surface;
        u.ui = 1;
        u.vertex_stride = 16;
        u.width = u.height = 64;
        u.scale = 1;
        u.vertices = verts;
        u.indices = idx;
        u.batches = &batch;
        u.chunks = &chunk;
        u.vertex_count = 4;
        u.index_count = 6;
        u.batch_count = 1;
        u.chunk_count = 1;
        auto withUi = [&](const EngUiDrawList& l) {
            EngFramePacket p = f;
            p.uis = &l;
            p.ui_count = 1;
            return p;
        };
        bad = f;
        bad.ui_count = 1;
        refused(bad, "one UI, and uis NULL");
        EngUiDrawList bu = u;
        bu.surface = 0;
        refused(withUi(bu), "a UI over surface 0");
        bu = u;
        bu.clear_color[1] = 1.5f;
        refused(withUi(bu), "a UI's clear colour past 1");
        bu.clear_color[1] = std::nanf("");
        refused(withUi(bu), "a UI's clear colour NaN");
        bu = u;
        bu.scale = 0;
        refused(withUi(bu), "a UI at scale 0");
        EngUiChunk bc = chunk;
        bc.vertex_count = 5;
        bu = u;
        bu.chunks = &bc;
        refused(withUi(bu), "a chunk past the vertices");
        const uint32_t far[6] = {0, 1, 2, 2, 1, 4};
        bu = u;
        bu.indices = far;
        refused(withUi(bu), "an index past its chunk's vertices");
        EngUiBatch bb = batch;
        bb.count = 9;
        bu = u;
        bu.batches = &bb;
        refused(withUi(bu), "a batch past its chunk's indices");
        bb = batch;
        bb.texture_kind = 2;
        refused(withUi(bu), "a batch of texture kind 2");
        const uint8_t rgba[4] = {255, 255, 255, 255};
        EngUiTexture tex{0, rgba, 1, 1};
        bad = f;
        bad.ui_images = &tex;
        bad.ui_image_count = 1;
        refused(bad, "a UI image with id 0");
        CHECK(P->present(self, nullptr) == ENG_ERROR_REFUSED, "none of them counted: present is still REFUSED");
        EngUiDrawList empty = u;   // nothing built: no arrays
        empty.vertices = nullptr;
        empty.indices = nullptr;
        empty.batches = nullptr;
        empty.chunks = nullptr;
        empty.vertex_count = empty.index_count = empty.batch_count = empty.chunk_count = 0;
        EngFramePacket ok = withUi(empty);
        CHECK(P->extract(self, &ok) == ENG_OK && P->present(self, nullptr) == ENG_OK,
              "an empty UI: taken, whether the renderer draws UI or not");
    }
    CHECK(P->present(self, nullptr) == ENG_ERROR_REFUSED, "a refused extract does not count: present is still REFUSED");

    EngPresentInfo small{};
    small.struct_size = 4;
    CHECK(P->extract(self, &f) == ENG_OK && P->present(self, &small) == ENG_ERROR_INVALID_ARGUMENT,
          "present into a too-small info: INVALID_ARGUMENT");
    CHECK(P->present(self, nullptr) == ENG_OK, "and that frame still presents");

    EngFramePacket empty = packetOf(nullptr, 0, 4);
    CHECK(P->extract(self, &empty) == ENG_OK && P->present(self, nullptr) == ENG_OK, "a frame with no views");

    EngSurfaceDesc d = offscreen();
    EngSurface gone = 0;
    P->create_surface(self, &d, &gone);
    P->destroy_surface(self, gone);
    EngRenderView gv = viewOf(gone, camera);
    EngFramePacket gf = packetOf(&gv, 1, 5);
    CHECK(P->extract(self, &gf) == ENG_ERROR_STALE_HANDLE, "a view into a destroyed surface: STALE_HANDLE (%s)",
          lastError(self).c_str());
    EngRenderView two[2] = {viewOf(s, camera), viewOf(s, camera)};
    two[1].viewport[2] = 32;
    two[1].viewport[3] = 16;
    EngFramePacket tf = packetOf(two, 2, 6);
    CHECK(P->extract(self, &tf) == ENG_OK && P->present(self, nullptr) == ENG_OK, "two views into one surface, one a corner");
    EngRenderView hv = viewOf(s, camera);
    hv.output_headroom = 4.0f;
    EngFramePacket hf = packetOf(&hv, 1, 7);
    CHECK(P->extract(self, &hf) == ENG_OK && P->present(self, nullptr) == ENG_OK,
          "an output headroom on an offscreen surface: taken, and ignored (contract 6)");
}

// ── 6b. What lasts only for the call, and surfaces that go in the middle ──
void checkLifetimes(void* self, EngEntity camera) {
    std::printf("6b. lifetimes\n");
    EngSurfaceDesc d = offscreen();
    EngSurface a = 0, b = 0;
    P->create_surface(self, &d, &a);
    P->create_surface(self, &d, &b);
    std::memset(&d, 0xee, sizeof d);
    {
        auto views = std::make_unique<EngRenderView[]>(2);
        views[0] = viewOf(a, camera);
        views[1] = viewOf(b, camera);
        auto line = std::make_unique<EngDebugLine>(EngDebugLine{{0, 0, 0}, {1, 2, 3}, {0, 1, 0}, 0});
        auto reloaded = std::make_unique<EngAsset>(1);
        auto f = std::make_unique<EngFramePacket>(packetOf(views.get(), 2, 7));
        f->debug_lines = line.get();
        f->debug_line_count = 1;
        f->reloaded_assets = reloaded.get();
        f->reloaded_asset_count = 1;
        CHECK(P->extract(self, f.get()) == ENG_OK, "extract");
        std::memset(static_cast<void*>(views.get()), 0xee, 2 * sizeof(EngRenderView));
        std::memset(static_cast<void*>(line.get()), 0xee, sizeof *line);
        std::memset(static_cast<void*>(f.get()), 0xee, sizeof *f);
    }
    CHECK(P->present(self, nullptr) == ENG_OK, "present, with the packet and its arrays overwritten and freed");
    EngRenderView two[2] = {viewOf(a, camera), viewOf(b, camera)};
    EngFramePacket f = packetOf(two, 2, 8);
    CHECK(P->extract(self, &f) == ENG_OK && P->resize_surface(self, a, 16, 16) == ENG_OK, "a surface resized after extract");
    P->destroy_surface(self, b);
    CHECK(P->present(self, nullptr) == ENG_OK, "and the other destroyed: the frame still presents");
    P->destroy_surface(self, a);
}

// ── 6d. Another world (contract 7) ──
void checkWorlds(const RendererConformance& c, void* self, EngSurface s, const Content& k) {
    const EngEntity camera = k.camera;
    std::printf("6d. another world\n");
    CHECK(P->set_world(self, nullptr) == ENG_ERROR_INVALID_ARGUMENT, "set_world(NULL): INVALID_ARGUMENT");
    EngRenderView v = viewOf(s, camera);
    EngFramePacket f = packetOf(&v, 1, 20);
    CHECK(P->extract(self, &f) == ENG_OK, "extract");
    CHECK(P->set_world(self, c.other_world ? c.other_world : c.world) == ENG_ERROR_REFUSED,
          "set_world between extract and present: REFUSED (%s)", lastError(self).c_str());
    CHECK(P->present(self, nullptr) == ENG_OK, "and that frame still presents");
    CHECK(P->set_world(self, c.world) == ENG_OK, "the world it reads, again: OK, nothing happens");
    CHECK(P->extract(self, &f) == ENG_OK && P->present(self, nullptr) == ENG_OK, "a frame after it");
    if (!c.other_world) {
        if (g_verbose) std::printf("  skip  switching worlds: no other world given\n");
        return;
    }
    const Snapshot before = snapshot(c, k);
    CHECK(P->set_world(self, c.other_world) == ENG_OK, "set_world(another): OK (%s)", lastError(self).c_str());
    EngRenderView none = viewOf(s, 0);   // the suite's camera is not in that world
    EngFramePacket g = packetOf(&none, 1, 21);
    bool frames = true;
    for (int i = 0; i < 4; ++i) frames = frames && P->extract(self, &g) == ENG_OK && P->present(self, nullptr) == ENG_OK;
    CHECK(frames, "frames of the other world (%s)", lastError(self).c_str());
    CHECK(P->set_world(self, c.world) == ENG_OK, "and back (%s)", lastError(self).c_str());
    frames = true;
    for (int i = 0; i < 4; ++i) frames = frames && P->extract(self, &f) == ENG_OK && P->present(self, nullptr) == ENG_OK;
    CHECK(frames, "frames of the first world again (%s)", lastError(self).c_str());
    CHECK(snapshot(c, k) == before, "the first world is as it was: read, never written");
}

// ── 6e. A surface's picture in a UI (contract 7) ──
void checkSurfaceImages(const RendererConformance& c, void* self, EngSurface s, EngEntity camera) {
    std::printf("6e. surface images\n");
    EngSurfaceDesc d = offscreen(32, 32);
    if (hasCap(ENG_RENDERER_CAP_EDITOR)) d.kind = ENG_SURFACE_EDITOR_VIEWPORT;
    EngSurface shown = 0;
    CHECK(P->create_surface(self, &d, &shown) == ENG_OK && shown, "an %s surface to show",
          d.kind == ENG_SURFACE_EDITOR_VIEWPORT ? "editor viewport" : "offscreen");
    EngRenderView views[2] = {viewOf(shown, camera), viewOf(s, camera)};
    EngFramePacket f = packetOf(views, 2, 30);
    EngUiDrawList u{};   // nothing built: no arrays, over s
    u.surface = s;
    u.ui = 7;
    u.vertex_stride = 16;
    u.width = u.height = 32;
    u.scale = 1;
    f.uis = &u;
    f.ui_count = 1;
    EngUiSurfaceImage m{40, shown, 0};
    f.ui_surface_images = &m;
    f.ui_surface_image_count = 1;
    CHECK(P->extract(self, &f) == ENG_OK && P->present(self, nullptr) == ENG_OK,
          "a surface shown as UI image 40: taken, whether the renderer draws UI or not (%s)", lastError(self).c_str());
    auto refused = [&](EngFramePacket bad, EngResult want, const char* what) {
        const EngResult r = P->extract(self, &bad);
        CHECK(r == want, "%s: %d (%d, %s)", what, want, r, lastError(self).c_str());
    };
    EngFramePacket bad = f;
    bad.ui_surface_images = nullptr;
    refused(bad, ENG_ERROR_INVALID_ARGUMENT, "one surface image, and the array NULL");
    bad = f;
    bad.reserved2 = 1;
    refused(bad, ENG_ERROR_INVALID_ARGUMENT, "the packet's reserved2");
    EngUiSurfaceImage bm = m;
    bad = f;
    bad.ui_surface_images = &bm;
    bm.id = 0;
    refused(bad, ENG_ERROR_INVALID_ARGUMENT, "a surface image with id 0");
    bm = m;
    bm.reserved = 1;
    refused(bad, ENG_ERROR_INVALID_ARGUMENT, "a surface image's reserved word");
    bm = m;
    bm.surface = 0;
    refused(bad, ENG_ERROR_INVALID_ARGUMENT, "a surface image of surface 0");
    {   // A UI over the surface it shows: refused. Over the shown surface but
        // not showing it (a game's UI over the Game View): taken.
        const float verts[4 * 4] = {};
        const uint32_t idx[6] = {0, 1, 2, 2, 1, 3};
        EngUiBatch batch{40, 1, 0, 6, 0};
        EngUiChunk chunk{0, 4, 0, 6, 0, 1};
        EngUiDrawList shows = u;
        shows.vertices = verts;
        shows.indices = idx;
        shows.batches = &batch;
        shows.chunks = &chunk;
        shows.vertex_count = 4;
        shows.index_count = 6;
        shows.batch_count = 1;
        shows.chunk_count = 1;
        shows.surface = shown;
        bad = f;
        bad.uis = &shows;
        refused(bad, ENG_ERROR_INVALID_ARGUMENT, "a UI showing the surface it draws over");
        EngUiDrawList over = u;   // no arrays: shows nothing
        over.surface = shown;
        EngUiDrawList both[2] = {over, u};
        EngFramePacket ok = f;
        ok.uis = both;
        ok.ui_count = 2;
        CHECK(P->extract(self, &ok) == ENG_OK && P->present(self, nullptr) == ENG_OK,
              "a UI over a shown surface, not showing it: taken (%s)", lastError(self).c_str());
    }
    EngUiSurfaceImage twice[2] = {m, m};
    twice[1].surface = shown;
    bad = f;
    bad.ui_surface_images = twice;
    bad.ui_surface_image_count = 2;
    refused(bad, ENG_ERROR_INVALID_ARGUMENT, "two surface images with one id");
    const uint8_t rgba[4] = {255, 255, 255, 255};
    EngUiTexture tex{40, rgba, 1, 1};
    bad = f;
    bad.ui_images = &tex;
    bad.ui_image_count = 1;
    refused(bad, ENG_ERROR_INVALID_ARGUMENT, "a surface image with a UI image's id");
    if (c.native_window && hasCap(ENG_RENDERER_CAP_WINDOW)) {
        EngSurfaceDesc wd = offscreen();
        wd.kind = ENG_SURFACE_WINDOW;
        wd.native_window = c.native_window;
        wd.native_display = c.native_display;
        EngSurface win = 0;
        if (P->create_surface(self, &wd, &win) == ENG_OK) {
            bm = m;
            bm.surface = win;
            bad = f;
            bad.ui_surface_images = &bm;
            refused(bad, ENG_ERROR_INVALID_ARGUMENT, "a surface image of a window");
            P->destroy_surface(self, win);
        }
    }
    CHECK(P->present(self, nullptr) == ENG_ERROR_REFUSED, "none of them counted: present is still REFUSED");
    // Shown in a frame and destroyed before its present: drawn without it.
    CHECK(P->extract(self, &f) == ENG_OK, "extract, showing it");
    P->destroy_surface(self, shown);
    CHECK(P->present(self, nullptr) == ENG_OK, "destroyed before present: the frame still presents");
    EngFramePacket gone = packetOf(&views[1], 1, 31);
    gone.uis = &u;
    gone.ui_count = 1;
    gone.ui_surface_images = &m;
    gone.ui_surface_image_count = 1;
    refused(gone, ENG_ERROR_STALE_HANDLE, "a surface image of a destroyed surface");
}

// ── 6f. UIs that end (contract 8) ──
void checkEndedUis(void* self, EngSurface s, EngEntity camera) {
    std::printf("6f. UIs that end\n");
    EngRenderView v = viewOf(s, camera);
    EngFramePacket f = packetOf(&v, 1, 40);
    EngUiDrawList u{};   // nothing built: no arrays
    u.surface = s;
    u.ui = 9;
    u.vertex_stride = 16;
    u.width = u.height = 32;
    u.scale = 1;
    bool ok = true;
    for (int i = 0; i < 4; ++i) {   // drawn, not drawn, drawn, not drawn
        EngFramePacket g = f;
        if (i % 2 == 0) { g.uis = &u; g.ui_count = 1; }
        ok = ok && P->extract(self, &g) == ENG_OK && P->present(self, nullptr) == ENG_OK;
    }
    CHECK(ok, "a UI drawn in some frames and not others: taken (%s)", lastError(self).c_str());
    const uint32_t ended[2] = {9, 12345};
    EngFramePacket e = f;
    e.ended_uis = ended;
    e.ended_ui_count = 2;
    CHECK(P->extract(self, &e) == ENG_OK && P->present(self, nullptr) == ENG_OK,
          "it ended, with one never seen: taken (%s)", lastError(self).c_str());
    auto refused = [&](EngFramePacket bad, const char* what) {
        const EngResult r = P->extract(self, &bad);
        CHECK(r == ENG_ERROR_INVALID_ARGUMENT, "%s: INVALID_ARGUMENT (%d, %s)", what, r, lastError(self).c_str());
    };
    EngFramePacket bad = e;
    bad.ended_uis = nullptr;
    refused(bad, "two ended, and the array NULL");
    bad = e;
    bad.reserved3 = 1;
    refused(bad, "the packet's reserved3");
    const uint32_t twice[2] = {9, 9};
    bad = e;
    bad.ended_uis = twice;
    refused(bad, "one UI ended twice");
    u.ui = 12345;
    bad = e;
    bad.uis = &u;
    bad.ui_count = 1;
    refused(bad, "a UI ended and drawn in one packet");
    CHECK(P->present(self, nullptr) == ENG_ERROR_REFUSED, "none of them counted: present is still REFUSED");
}

// ── 6g. As many UIs as the table says (contract 9) ──
void checkUiLimit(void* self, EngSurface s, EngEntity camera) {
    std::printf("6g. the UI limit\n");
    if (!hasCap(ENG_RENDERER_CAP_UI)) {
        if (g_verbose) std::printf("  skip  no CAP_UI: its lists are not counted\n");
        return;
    }
    std::vector<EngUiDrawList> lists(size_t(P->max_ui_count) + 1);
    for (size_t i = 0; i < lists.size(); ++i) {   // nothing built: no arrays
        EngUiDrawList& u = lists[i];
        u.surface = s;
        u.ui = uint32_t(100 + i);
        u.vertex_stride = 16;
        u.width = u.height = 32;
        u.scale = 1;
    }
    EngRenderView v = viewOf(s, camera);
    EngFramePacket f = packetOf(&v, 1, 45);
    f.uis = lists.data();
    f.ui_count = P->max_ui_count;
    CHECK(P->extract(self, &f) == ENG_OK && P->present(self, nullptr) == ENG_OK, "%u UIs, its max_ui_count: taken (%s)",
          P->max_ui_count, lastError(self).c_str());
    f.ui_count = P->max_ui_count + 1;
    const EngResult r = P->extract(self, &f);
    CHECK(r == ENG_ERROR_INVALID_ARGUMENT, "one more: INVALID_ARGUMENT (%d, %s)", r, lastError(self).c_str());
    std::vector<uint32_t> ended;
    for (const EngUiDrawList& u : lists) ended.push_back(u.ui);
    EngFramePacket e = packetOf(&v, 1, 46);
    e.ended_uis = ended.data();
    e.ended_ui_count = uint32_t(ended.size());
    CHECK(P->extract(self, &e) == ENG_OK && P->present(self, nullptr) == ENG_OK, "and ended (%s)", lastError(self).c_str());
}

// ── 6c. An asset reloaded, then deleted ──
void checkAssets(FakeHost& h, void* self, EngSurface s, EngEntity camera) {
    std::printf("6c. assets that change and go\n");
    const EngAsset one[] = {kMeshAsset};
    bool ok = true;
    uint64_t frame = 50;
    auto run = [&](bool named) {
        EngRenderView v = viewOf(s, camera);
        EngFramePacket f = packetOf(&v, 1, frame++);
        if (named) { f.reloaded_assets = one; f.reloaded_asset_count = 1; }
        ok = ok && P->extract(self, &f) == ENG_OK && P->present(self, nullptr) == ENG_OK;
    };
    run(false);
    h.revision = 2;
    run(true);
    run(false);
    CHECK(ok, "an asset reloaded: frames go on");
    h.deleted = true;
    run(true);
    run(false);
    CHECK(ok, "and deleted: frames go on without it");
    h.deleted = false;
    run(true);
    CHECK(ok, "and back");
    CHECK(h.outstanding >= 0, "never released more than it acquired (%d)", h.outstanding);
}

// ── 7. Read-only, with 10's assets in the packets ──
void checkReadOnly(const RendererConformance& c, void* self, EngSurface s, const Content& k) {
    std::printf("7. read-only\n");
    const Snapshot before = snapshot(c, k);
    CHECK(!before.bytes.empty() && before.entities >= k.entities.size(), "the suite's content is there (%zu values, %llu entities)",
          before.bytes.size(), (unsigned long long)before.entities);
    const EngAsset reloaded[] = {kMeshAsset, kLoadingAsset, 99};
    EngDebugLine line{{0, 0, 0}, {1, 2, 3}, {0, 1, 0}, 0};
    bool ok = true;
    for (uint64_t i = 0; i < 30; ++i) {
        EngRenderView v = viewOf(s, k.camera);
        EngFramePacket f = packetOf(&v, 1, 100 + i);
        f.debug_lines = &line;
        f.debug_line_count = 1;
        if (i % 10 == 0) {
            f.reloaded_assets = reloaded;
            f.reloaded_asset_count = 3;
        }
        ok = ok && P->extract(self, &f) == ENG_OK && P->present(self, nullptr) == ENG_OK;
    }
    CHECK(ok, "thirty frames, with debug lines and reloaded assets (one loaded, one loading, one unknown)");
    const Snapshot after = snapshot(c, k);
    CHECK(after.bytes == before.bytes, "every component the suite placed holds the same bytes");
    CHECK(after.entities == before.entities, "the same entities (%llu)", (unsigned long long)after.entities);
    if (c.hash_world)
        CHECK(after.hash == before.hash, "the same simulation hash (%016llx)", (unsigned long long)after.hash);
}

// ── 8. Optional parts ──
// ── 7b. A real window (WO-099 slice 14) ──
// What a game does with its window: frames drawn and presented into it, the
// window resized and drawn again, vsync turned off and on where the renderer
// offers "present", the surface destroyed and the frames going on without it.
// Only with a window given (RendererConformance::native_window) and CAP_WINDOW.
void checkWindow(const RendererConformance& c, void* self, EngSurface s, EngEntity camera) {
    std::printf("7b. a real window\n");
    if (!c.native_window || !hasCap(ENG_RENDERER_CAP_WINDOW)) {
        if (g_verbose) std::printf("  skip  no window given, or no CAP_WINDOW\n");
        return;
    }
    EngSurfaceDesc wd = offscreen(320, 180);
    wd.kind = ENG_SURFACE_WINDOW;
    wd.native_window = c.native_window;
    wd.native_display = c.native_display;
    EngSurface win = 0;
    CHECK(P->create_surface(self, &wd, &win) == ENG_OK && win, "a window surface, 320 x 180");
    if (!win) return;
    static uint64_t frame = 200;
    // Frames into the window and the offscreen surface beside it, until one
    // reaches the window (a renderer may skip a window's first frames while
    // its swap chain is made), at most 30: how many presented.
    const auto frames = [&](int n) {
        int presented = 0;
        bool ok = true;
        for (int i = 0; i < n; ++i) {
            const EngRenderView views[2] = {viewOf(win, camera), viewOf(s, camera)};
            const EngFramePacket f = packetOf(views, 2, frame++);
            EngPresentInfo info{};
            info.struct_size = sizeof info;
            ok = ok && P->extract(self, &f) == ENG_OK && P->present(self, &info) == ENG_OK;
            if (info.presented) ++presented;
        }
        return ok ? presented : -1;
    };
    int n = frames(30);
    CHECK(n > 0, "30 frames drawn into it: every call OK, %d reached the window", n);
    CHECK(P->resize_surface(self, win, 200, 120) == ENG_OK, "the window resized to 200 x 120");
    n = frames(30);
    CHECK(n > 0, "30 frames after the resize: %d reached the window", n);
    if (auto* pr = static_cast<const EngRendererPresent*>(P->query_interface(self, ENG_RENDERER_PRESENT, 1))) {
        CHECK(pr->set_vsync(self, ENG_FALSE) == ENG_OK, "'present': vsync off");
        n = frames(30);
        CHECK(n > 0, "30 frames with vsync off: %d reached the window", n);
        CHECK(pr->set_vsync(self, ENG_TRUE) == ENG_OK, "'present': vsync on again");
        n = frames(30);
        CHECK(n > 0, "30 frames with vsync on again: %d reached the window", n);
    } else if (g_verbose) {
        std::printf("  --    'present' 1: not offered (the window always waits)\n");
    }
    P->destroy_surface(self, win);
    const EngRenderView gone = viewOf(win, camera);
    const EngFramePacket g = packetOf(&gone, 1, frame++);
    CHECK(P->extract(self, &g) == ENG_ERROR_STALE_HANDLE, "a view of the destroyed window: STALE_HANDLE");
    const EngRenderView alone = viewOf(s, camera);
    const EngFramePacket a = packetOf(&alone, 1, frame++);
    EngPresentInfo info{};
    info.struct_size = sizeof info;
    CHECK(P->extract(self, &a) == ENG_OK && P->present(self, &info) == ENG_OK && !info.presented,
          "the frames go on offscreen, reaching no window");
}

void checkOptional(void* self, EngSurface s) {
    std::printf("8. optional parts\n");
    CHECK(P->query_interface(self, "no.such.part", 1) == nullptr, "an unknown name: NULL");
    CHECK(P->query_interface(self, nullptr, 1) == nullptr, "a NULL name: NULL");
    if (hasCap(ENG_RENDERER_CAP_EDITOR))   // the editor's UI, and its thumbnails and checks
        CHECK(hasCap(ENG_RENDERER_CAP_UI) && P->query_interface(self, ENG_RENDERER_CAPTURE, 1),
              "with CAP_EDITOR: CAP_UI and 'capture' 1 too");
    const char* names[] = {ENG_RENDERER_PICKING, ENG_RENDERER_STATS, ENG_RENDERER_CAPTURE, ENG_RENDERER_RELOAD,
                           ENG_RENDERER_PRESENT};
    for (const char* n : names) {
        CHECK(P->query_interface(self, n, 0) == nullptr && P->query_interface(self, n, 999) == nullptr,
              "'%s' at versions 0 and 999: NULL", n);
        const void* part = P->query_interface(self, n, 1);
        if (!part) {
            if (g_verbose) std::printf("  --    '%s' 1: not offered\n", n);
            continue;
        }
        const uint32_t* head = static_cast<const uint32_t*>(part);
        CHECK(head[1] == 1, "'%s' 1: says version 1", n);
        if (std::strcmp(n, ENG_RENDERER_STATS) == 0) {
            auto* st = static_cast<const EngRendererStats*>(part);
            EngRendererFrameStats fs{};
            fs.struct_size = sizeof fs;
            CHECK(st->struct_size >= sizeof *st && st->get, "'stats' is well-formed");
            CHECK(st->get(self, nullptr) == ENG_ERROR_INVALID_ARGUMENT && st->get(self, &fs) == ENG_OK,
                  "stats: NULL refused; read (%u draws)", fs.draws);
        } else if (std::strcmp(n, ENG_RENDERER_PICKING) == 0) {
            auto* pk = static_cast<const EngRendererPicking*>(part);
            EngEntity e = 1;
            CHECK(pk->struct_size >= sizeof *pk && pk->pick, "'picking' is well-formed");
            const EngResult r = pk->pick(self, s, 0, 0, &e);
            CHECK(r == ENG_OK || r == ENG_NOT_READY, "picking a pixel: OK or NOT_READY (%d)", r);
        } else if (std::strcmp(n, ENG_RENDERER_CAPTURE) == 0) {
            auto* cp = static_cast<const EngRendererCapture*>(part);
            uint64_t size = 0;
            CHECK(cp->struct_size >= sizeof *cp && cp->read_pixels, "'capture' is well-formed");
            const EngResult r = cp->read_pixels(self, s, nullptr, &size);
            CHECK(r == ENG_ERROR_BUFFER_TOO_SMALL && size == 64u * 32u * 4u, "capture with no room: BUFFER_TOO_SMALL and the size (%llu)",
                  (unsigned long long)size);
        } else if (std::strcmp(n, ENG_RENDERER_PRESENT) == 0) {
            auto* pr = static_cast<const EngRendererPresent*>(part);
            CHECK(pr->struct_size >= sizeof *pr && pr->set_vsync, "'present' is well-formed");
            CHECK(pr->set_vsync(self, ENG_TRUE) == ENG_OK, "present: vsync on, as it starts, is OK");
        } else {
            auto* rl = static_cast<const EngRendererReload*>(part);
            CHECK(rl->struct_size >= sizeof *rl && rl->reload_shaders, "'reload' is well-formed");
        }
    }
}

// ── 9. Errors ──
void checkErrors(void* self) {
    std::printf("9. errors\n");
    P->present(self, nullptr);   // REFUSED: leaves a reason
    const uint32_t n = P->last_error(self, nullptr, 0);
    char four[4] = {'x', 'x', 'x', 'x'};
    const uint32_t m = P->last_error(self, four, sizeof four);
    CHECK(n > 3 && m == n && four[3] == '\0' && std::strlen(four) == 3,
          "last_error: the whole length (%u) whatever the capacity, cut and terminated", n);
}

}  // namespace

int runRendererConformance(const RendererConformance& c) {
    g_failures = 0;
    g_verbose = c.verbose;
    P = c.provider;
    if (!P || !c.world) {
        std::printf("  FAIL  no renderer, or no world\n");
        return 1;
    }
    std::printf("renderer conformance: '%s'\n", P->name ? P->name : "?");
    checkTable();
    if (g_failures) return g_failures;   // the rest would call through a broken table
    checkManifest(c.manifest_path);

    FakeHost fake;
    fake.host.struct_size = sizeof fake.host;
    fake.host.user = &fake;
    fake.host.acquire_asset = acquireAsset;
    fake.host.release_asset = releaseAsset;
    fake.host.find_asset = findAsset;
    fake.host.get_pose = getPose;
    const Content content = addContent(c.world);

    void* self = checkCreate(c.world, &fake.host);
    if (!self) return g_failures;
    checkThreads(self);
    const EngSurface s = checkSurfaces(c, self);
    checkFrame(self, s, content.camera);
    checkLifetimes(self, content.camera);
    checkWorlds(c, self, s, content);
    checkSurfaceImages(c, self, s, content.camera);
    checkEndedUis(self, s, content.camera);
    checkUiLimit(self, s, content.camera);
    checkAssets(fake, self, s, content.camera);
    checkReadOnly(c, self, s, content);
    checkWindow(c, self, s, content.camera);
    checkOptional(self, s);
    checkErrors(self);

    std::printf("10. assets\n");
    P->destroy(self);   // with a surface still alive: it frees it
    CHECK(fake.outstanding == 0, "every acquire was released by destroy (%d acquired, %d outstanding)", fake.acquires,
          fake.outstanding);
    std::printf(g_failures ? "renderer conformance: %d FAILED\n" : "renderer conformance: passed\n", g_failures);
    return g_failures;
}
