// renderer_kit_test — the renderer kit keeps the contract's promises for
// every renderer (src/render/renderer_provider_kit.h; the review of 1d8e52f).
//
// A rigged renderer that throws, refuses or loses its device on demand, called
// through its table as an engine calls any renderer:
//   1. nothing unwinds out of a call: std::bad_alloc is OUT_OF_MEMORY, any
//      other exception INTERNAL, each with its reason; a renderer that throws
//      while it is made is freed and never handed out
//   2. present: INVALID_ARGUMENT, REFUSED and WRONG_THREAD from the renderer
//      keep the frame waiting; any other failure drops it
//   3. a resize the renderer refuses keeps the surface at its old size
//   4. DEVICE_LOST latches: every later call but destroy says it again, and no
//      hook runs until destroy
// Headless, no device, no engine: the kit only.
#include "render/renderer_provider_kit.h"

#include <cstdio>
#include <cstring>
#include <new>
#include <stdexcept>
#include <string>

namespace {

int g_failures = 0;
#define CHECK(c, ...) do { const bool ok_ = (c); std::printf(ok_ ? "  ok    " : "  FAIL  "); std::printf(__VA_ARGS__); \
                           std::printf("\n"); if (!ok_) ++g_failures; } while (0)

enum class Throw { None, BadAlloc, Std, Other };
[[noreturn]] void raise(Throw t) {
    switch (t) {
        case Throw::BadAlloc: throw std::bad_alloc();
        case Throw::Std: throw std::runtime_error("the rig threw");
        default: throw 42;
    }
}

Throw g_ctorThrows = Throw::None, g_initThrows = Throw::None;
int g_alive = 0;

struct Rig final : rendererkit::Renderer {
    static constexpr const char* kName = "rig";
    static constexpr EngRendererCaps kCaps = ENG_RENDERER_CAP_WINDOW | ENG_RENDERER_CAP_HEADLESS;   // no HDR
    static constexpr const char* const* kProfiles = nullptr;
    static constexpr uint32_t kProfileCount = 0;
    static constexpr uint32_t kMaxUiCount = 0;

    Throw onMade = Throw::None, onResized = Throw::None, onExtracted = Throw::None, onPresented = Throw::None,
          onPart = Throw::None, onWorld = Throw::None;
    EngWorld* worldSeen = nullptr;
    EngResult madeResult = ENG_OK, resizedResult = ENG_OK, extractedResult = ENG_OK, presentedResult = ENG_OK;
    uint32_t resizedTo = 0, oldWhileResizing = 0;
    int hooks = 0, gone = 0, shutdowns = 0;

    Rig() {
        if (g_ctorThrows != Throw::None) raise(g_ctorThrows);
        ++g_alive;
    }
    ~Rig() override { --g_alive; }
    EngResult init(const EngRendererCreateDesc&, std::string&) override {
        if (g_initThrows != Throw::None) raise(g_initThrows);
        return ENG_OK;
    }
    EngResult surfaceMade(EngSurface, const rendererkit::Surface&) override {
        ++hooks;
        if (onMade != Throw::None) raise(onMade);
        return madeResult;
    }
    EngResult surfaceResized(EngSurface id, const rendererkit::Surface& s) override {
        ++hooks;
        resizedTo = s.width;
        oldWhileResizing = surface(id) ? surface(id)->width : 0;
        if (onResized != Throw::None) raise(onResized);
        return resizedResult == ENG_OK ? ENG_OK : fail(resizedResult, "resize_surface: the rig refused");
    }
    void surfaceGone(EngSurface) override { ++gone; }
    EngResult extracted(const EngFramePacket&) override {
        ++hooks;
        if (onExtracted != Throw::None) raise(onExtracted);
        return extractedResult == ENG_OK ? ENG_OK : fail(extractedResult, "extract: the rig said so");
    }
    EngResult presented(EngPresentInfo&) override {
        ++hooks;
        if (onPresented != Throw::None) raise(onPresented);
        return presentedResult == ENG_OK ? ENG_OK : fail(presentedResult, "present: the rig said so");
    }
    const void* part(const char*, uint32_t) override;
    EngResult worldChanged(EngWorld* w) override {
        worldSeen = world();   // the old one, still the kit's during the hook
        if (onWorld != Throw::None) raise(onWorld);
        return ENG_OK;
    }
    void shutdown() override { ++shutdowns; }
};

EngResult rigStats(void* p, EngRendererFrameStats* out) {
    return rendererkit::call<Rig>(p, "stats.get", [&](Rig* r) -> EngResult {
        if (r->onPart != Throw::None) raise(r->onPart);
        out->draws = 7;
        return ENG_OK;
    });
}
const EngRendererStats kRigStats = {(uint32_t)sizeof(EngRendererStats), 1u, rigStats};
const void* Rig::part(const char* name, uint32_t) {
    if (onPart != Throw::None && std::strcmp(name, "throws") == 0) raise(onPart);
    return std::strcmp(name, ENG_RENDERER_STATS) == 0 ? &kRigStats : nullptr;
}

const EngRendererProvider* P = rendererkit::table<Rig>();
int g_worldStandIn = 0;   // the kit only checks that a world is given
EngResult noAcquire(void*, EngAsset, EngAssetBytes*) { return ENG_ERROR_NOT_FOUND; }
void noRelease(void*, EngAsset) {}
EngResult noFind(void*, EngAssetKind, const char*, EngAsset*) { return ENG_ERROR_NOT_FOUND; }
EngResult noPose(void*, EngEntity, const float**, uint32_t*) { return ENG_ERROR_NOT_FOUND; }
EngRendererHost makeHost() {
    EngRendererHost h{};
    h.struct_size = sizeof h;
    h.acquire_asset = noAcquire;
    h.release_asset = noRelease;
    h.find_asset = noFind;
    h.get_pose = noPose;
    return h;
}
EngRendererHost g_host = makeHost();

EngResult make(void** self, std::string& reason) {
    EngRendererCreateDesc d{};
    d.struct_size = sizeof d;
    d.contract_version = ENG_RENDERER_CONTRACT_VERSION;
    d.world = reinterpret_cast<EngWorld*>(&g_worldStandIn);
    d.host = &g_host;
    char buf[256] = "unset";
    const EngResult r = P->create(&d, self, buf, sizeof buf);
    reason = buf;
    return r;
}
std::string lastError(void* self) {
    char buf[320];
    P->last_error(self, buf, sizeof buf);
    return buf;
}
EngSurface offscreen(void* self, uint32_t w = 16, EngResult* result = nullptr) {
    EngSurfaceDesc d{};
    d.struct_size = sizeof d;
    d.kind = ENG_SURFACE_OFFSCREEN;
    d.width = w;
    d.height = 16;
    EngSurface s = 0;
    const EngResult r = P->create_surface(self, &d, &s);
    if (result) *result = r;
    return s;
}
EngFramePacket packet() {
    static uint64_t n = 0;
    EngFramePacket f{};
    f.struct_size = sizeof f;
    f.frame_index = ++n;
    return f;
}

}  // namespace

int main() {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    std::printf("renderer_kit_test\n");

    std::printf("1. nothing unwinds out\n");
    std::string reason;
    void* self = nullptr;
    g_ctorThrows = Throw::BadAlloc;
    CHECK(make(&self, reason) == ENG_ERROR_OUT_OF_MEMORY && !self && reason == "create: out of memory",
          "a constructor throwing bad_alloc: OUT_OF_MEMORY, nothing handed out (%s)", reason.c_str());
    g_ctorThrows = Throw::None;
    g_initThrows = Throw::Std;
    CHECK(make(&self, reason) == ENG_ERROR_INTERNAL && !self && reason == "create: the rig threw" && g_alive == 0,
          "init throwing: INTERNAL by its what(), and the object freed (%s, %d alive)", reason.c_str(), g_alive);
    g_initThrows = Throw::Other;
    CHECK(make(&self, reason) == ENG_ERROR_INTERNAL && !self && g_alive == 0,
          "init throwing a non-exception: INTERNAL (%s)", reason.c_str());
    g_initThrows = Throw::None;
    CHECK(make(&self, reason) == ENG_OK && self, "made");
    Rig* rig = static_cast<Rig*>(self);

    rig->onMade = Throw::BadAlloc;
    EngResult made = ENG_OK;
    const EngSurface none = offscreen(self, 16, &made);
    CHECK(made == ENG_ERROR_OUT_OF_MEMORY && !none && rig->surfaces().empty(),
          "create_surface's hook throwing bad_alloc: OUT_OF_MEMORY, no surface (%s)", lastError(self).c_str());
    rig->onMade = Throw::None;
    const EngSurface s = offscreen(self);
    CHECK(s != 0 && rig->surfaces().size() == 1, "then a surface is made (%u)", s);

    {   // contract 6: an HDR window, from a renderer without CAP_HDR_OUTPUT
        EngSurfaceDesc d{};
        d.struct_size = sizeof d;
        d.kind = ENG_SURFACE_WINDOW;
        d.width = d.height = 16;
        d.flags = ENG_SURFACE_F_HDR;
        d.native_window = &d;   // never looked at
        EngSurface w = 0;
        const int before = rig->hooks;
        CHECK(P->create_surface(self, &d, &w) == ENG_ERROR_UNSUPPORTED && !w && rig->hooks == before &&
                  lastError(self).find("no HDR windows") != std::string::npos,
              "an HDR window without CAP_HDR_OUTPUT: UNSUPPORTED, the renderer never asked (%s)",
              lastError(self).c_str());
    }

    rig->onExtracted = Throw::Std;
    EngFramePacket f = packet();
    CHECK(P->extract(self, &f) == ENG_ERROR_INTERNAL && lastError(self) == "extract: the rig threw",
          "extract's hook throwing: INTERNAL (%s)", lastError(self).c_str());
    CHECK(P->present(self, nullptr) == ENG_ERROR_REFUSED, "and no frame: present is REFUSED");
    rig->onExtracted = Throw::None;

    rig->onPart = Throw::Std;
    CHECK(P->query_interface(self, "throws", 1) == nullptr && lastError(self) == "query_interface: the rig threw",
          "query_interface's hook throwing: none (%s)", lastError(self).c_str());
    rig->onPart = Throw::None;
    auto* stats = static_cast<const EngRendererStats*>(P->query_interface(self, ENG_RENDERER_STATS, 1));
    EngRendererFrameStats fs{};
    fs.struct_size = sizeof fs;
    CHECK(stats && stats->get(self, &fs) == ENG_OK && fs.draws == 7, "a part's function through rendererkit::call");
    rig->onPart = Throw::BadAlloc;
    CHECK(stats && stats->get(self, &fs) == ENG_ERROR_OUT_OF_MEMORY && lastError(self) == "stats.get: out of memory",
          "a part's function throwing: OUT_OF_MEMORY (%s)", lastError(self).c_str());
    rig->onPart = Throw::None;

    std::printf("2. present keeps or drops the frame as the contract says\n");
    for (EngResult kept : {ENG_ERROR_REFUSED, ENG_ERROR_INVALID_ARGUMENT, ENG_ERROR_WRONG_THREAD}) {
        f = packet();
        P->extract(self, &f);
        rig->presentedResult = kept;
        const EngResult first = P->present(self, nullptr);
        rig->presentedResult = ENG_OK;
        CHECK(first == kept && P->present(self, nullptr) == ENG_OK,
              "the renderer's present said %d: the frame still waits, and presents on the retry", kept);
    }
    f = packet();
    P->extract(self, &f);
    rig->presentedResult = ENG_ERROR_INTERNAL;
    const EngResult dropped = P->present(self, nullptr);
    rig->presentedResult = ENG_OK;
    CHECK(dropped == ENG_ERROR_INTERNAL && P->present(self, nullptr) == ENG_ERROR_REFUSED,
          "INTERNAL dropped it: the next present is REFUSED");
    f = packet();
    P->extract(self, &f);
    rig->onPresented = Throw::Std;
    const EngResult threw = P->present(self, nullptr);
    rig->onPresented = Throw::None;
    CHECK(threw == ENG_ERROR_INTERNAL && P->present(self, nullptr) == ENG_ERROR_REFUSED,
          "present's hook throwing: INTERNAL, the frame dropped");

    std::printf("3. a refused resize keeps the old size\n");
    rig->resizedResult = ENG_ERROR_OUT_OF_MEMORY;
    CHECK(P->resize_surface(self, s, 64, 16) == ENG_ERROR_OUT_OF_MEMORY && rig->surface(s)->width == 16,
          "refused: still 16 wide (%u)", rig->surface(s)->width);
    CHECK(rig->resizedTo == 64 && rig->oldWhileResizing == 16, "the hook saw the new size, the table the old");
    rig->resizedResult = ENG_OK;
    rig->onResized = Throw::BadAlloc;
    CHECK(P->resize_surface(self, s, 64, 16) == ENG_ERROR_OUT_OF_MEMORY && rig->surface(s)->width == 16,
          "throwing: still 16 wide");
    rig->onResized = Throw::None;
    CHECK(P->resize_surface(self, s, 64, 16) == ENG_OK && rig->surface(s)->width == 64, "accepted: 64 wide");

    std::printf("3b. a refused world keeps the old one\n");
    int otherStandIn = 0;
    EngWorld* const first = rig->world();
    EngWorld* const other = reinterpret_cast<EngWorld*>(&otherStandIn);
    rig->onWorld = Throw::Std;
    CHECK(P->set_world(self, other) == ENG_ERROR_INTERNAL && rig->world() == first,
          "set_world's hook throwing: INTERNAL, the old world kept (%s)", lastError(self).c_str());
    rig->onWorld = Throw::None;
    CHECK(P->set_world(self, other) == ENG_OK && rig->world() == other && rig->worldSeen == first,
          "accepted: the hook saw the old world, the kit holds the new");
    rig->worldSeen = nullptr;
    CHECK(P->set_world(self, other) == ENG_OK && rig->worldSeen == nullptr, "the same world: no hook");
    CHECK(P->set_world(self, first) == ENG_OK && rig->world() == first, "and back");

    std::printf("4. DEVICE_LOST latches\n");
    rig->extractedResult = ENG_ERROR_DEVICE_LOST;
    f = packet();
    CHECK(P->extract(self, &f) == ENG_ERROR_DEVICE_LOST, "extract's hook lost the device");
    rig->extractedResult = ENG_OK;
    const int hooksBefore = rig->hooks;
    f = packet();
    EngResult again = ENG_OK;
    offscreen(self, 16, &again);
    CHECK(again == ENG_ERROR_DEVICE_LOST, "create_surface: DEVICE_LOST");
    CHECK(P->resize_surface(self, s, 32, 16) == ENG_ERROR_DEVICE_LOST, "resize_surface: DEVICE_LOST");
    CHECK(P->extract(self, &f) == ENG_ERROR_DEVICE_LOST, "extract: DEVICE_LOST");
    CHECK(P->present(self, nullptr) == ENG_ERROR_DEVICE_LOST, "present: DEVICE_LOST");
    CHECK(stats && stats->get(self, &fs) == ENG_ERROR_DEVICE_LOST, "a part's function: DEVICE_LOST");
    CHECK(P->set_world(self, reinterpret_cast<EngWorld*>(&g_worldStandIn)) == ENG_ERROR_DEVICE_LOST,
          "set_world: DEVICE_LOST");
    CHECK(rig->hooks == hooksBefore, "and no hook ran (%d)", rig->hooks - hooksBefore);
    const int goneBefore = rig->gone;
    P->destroy_surface(self, s);
    CHECK(rig->gone == goneBefore && rig->surfaces().empty(), "destroy_surface: forgotten, no hook");
    P->destroy(self);
    CHECK(g_alive == 0, "destroy still frees it");

    std::printf(g_failures ? "\nFAILED: %d\n" : "\nall passed\n", g_failures);
    return g_failures ? 1 : 0;
}
