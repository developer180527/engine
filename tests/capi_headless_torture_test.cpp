// ── capi_headless_torture_test — a headless engine through its C API, abused ──
// The headless C API engine as a server or a tool runs it: `none` behind the
// renderer contract (WO-099 slice 11), uploads off (slice 10), staging as CPU
// bytes (slice 12). Each life makes an engine and a world, does thousands of
// random things to them, and ends them with work still in flight.
//
//   assets   cooked meshes and textures loaded now and in the background, good,
//            truncated, junk, empty, missing, and one rewritten by another
//            thread while it loads; unloaded, shared, requested again. Good ones
//            load with no GPU object of the engine's; bad ones are refused and
//            stop loading; after a life's unloads the mesh count is back.
//   timers   repeating and one-shot, paused and resumed, taken, destroyed:
//            fires within a step of seconds/step-length, none while paused, a
//            one-shot once, an ended handle STALE forever, never another's.
//   names    random bytes as entity names: UTF-8 accepted and findable,
//            anything else refused with no entity made.
//   streams  a core.Transform stream read through engReadChanges against a
//            provider's copy, with moves, parents, deletions between reads.
//   garbage  random ids, components, sizes and NULLs into many calls:
//            an error with a message, never a crash, never ENG_ERROR_INTERNAL.
//
//   capi_headless_torture_test quick          3 lives x 2 000 operations
//   capi_headless_torture_test <lives> <ops>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <limits>
#include <map>
#include <random>
#include <set>
#include <string>
#include <thread>
#include <vector>

#include <eng/engine.h>

#include "capi/eng_internal.h"
#include "render/asset_registry.h"
#include "render/mesh.h"
#include "render/primitive_library.h"
#include "render/texture.h"
#include "render/texture_registry.h"
#include "render/vertex.h"
#include "runtime/runtime.h"
#include <assetlib/mesh_asset.h>
#include <assetlib/texture_asset.h>

namespace fs = std::filesystem;

namespace {

int g_failures = 0;
std::map<std::string, uint64_t> g_counts;

void fail(int life, int op, const std::string& what) {
    if (g_failures < 30) std::printf("  FAIL  life %d op %d: %s (last error: %s)\n", life, op, what.c_str(),
                                     engGetLastErrorMessage());
    ++g_failures;
}

void writeTexture(const fs::path& p, uint8_t r, uint32_t size) {
    assetlib::TextureAsset t;
    t.header.width = t.header.height = size;
    t.header.colourSpace = assetlib::kTexColourSrgb;
    for (uint32_t i = 0; i < size * size; ++i) t.pixels.insert(t.pixels.end(), {r, 0, 0, 255});
    assetlib::saveTexture(t, p);
}

void writeCube(const fs::path& p, float half) {
    assetlib::MeshAsset m;
    std::vector<Vertex> v;
    std::vector<uint32_t> idx;
    PrimitiveLibrary::cubeGeometry(v, idx);
    m.header.vertexFlags = Vertex::kVertexFlags;
    m.header.vertexStride = sizeof(Vertex);
    m.header.vertexCount = uint32_t(v.size());
    m.header.indexCount = uint32_t(idx.size());
    m.header.submeshCount = 1;
    m.header.materialCount = 1;
    for (int i = 0; i < 3; ++i) { m.header.boundsMin[i] = -half; m.header.boundsMax[i] = half; }
    m.vertexData.assign(reinterpret_cast<const uint8_t*>(v.data()), reinterpret_cast<const uint8_t*>(v.data() + v.size()));
    m.indexData.assign(reinterpret_cast<const uint8_t*>(idx.data()),
                       reinterpret_cast<const uint8_t*>(idx.data() + idx.size()));
    assetlib::MeshSubmesh sub;
    sub.indexCount = m.header.indexCount;
    m.submeshes.push_back(sub);
    assetlib::CookedMaterial cm;
    cm.flags = assetlib::kMatFlag_HasBaseColor;
    std::snprintf(cm.baseColorPath, sizeof cm.baseColorPath, "%s", "t0.ctex");
    m.materials.push_back(cm);
    assetlib::saveMesh(m, p);
}

std::vector<uint8_t> readAll(const fs::path& p) {
    std::ifstream f(p, std::ios::binary);
    return {std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>()};
}
void writeAll(const fs::path& p, const std::vector<uint8_t>& b, size_t n) {
    std::ofstream f(p, std::ios::binary | std::ios::trunc);
    f.write(reinterpret_cast<const char*>(b.data()), std::streamsize(std::min(n, b.size())));
}

struct Fixtures {
    fs::path dir;
    std::vector<std::string> goodMesh, goodTex, badMesh, badTex;
    std::string fluxMesh;
    std::vector<uint8_t> fluxBytes;
    explicit Fixtures(uint32_t seed) {
        dir = fs::temp_directory_path() / ("capi_headless_torture_" + std::to_string(seed));
        fs::remove_all(dir);
        fs::create_directories(dir);
        std::mt19937 rng(seed);
        for (int i = 0; i < 4; ++i) {
            const fs::path t = dir / ("t" + std::to_string(i) + ".ctex");
            writeTexture(t, uint8_t(60 * i), 2u << i);
            goodTex.push_back(t.string());
        }
        for (int i = 0; i < 8; ++i) {
            const fs::path m = dir / ("m" + std::to_string(i) + ".cmesh");
            writeCube(m, 0.5f + float(i));
            goodMesh.push_back(m.string());
        }
        const std::vector<uint8_t> mb = readAll(goodMesh[0]), tb = readAll(goodTex[3]);
        auto bad = [&](const char* name, const std::vector<uint8_t>& from, size_t n, bool junk,
                       std::vector<std::string>& out) {
            const fs::path p = dir / name;
            std::vector<uint8_t> b = from;
            if (junk) for (auto& c : b) c = uint8_t(rng());
            writeAll(p, b, n);
            out.push_back(p.string());
        };
        for (size_t cut : {size_t(1), size_t(8), size_t(31), size_t(64), mb.size() / 2, mb.size() - 1})
            bad(("cut" + std::to_string(cut) + ".cmesh").c_str(), mb, cut, false, badMesh);
        bad("junk.cmesh", mb, mb.size(), true, badMesh);
        bad("empty.cmesh", mb, 0, false, badMesh);
        badMesh.push_back((dir / "missing.cmesh").string());
        for (size_t cut : {size_t(4), size_t(32), tb.size() / 2, tb.size() - 1})
            bad(("cut" + std::to_string(cut) + ".ctex").c_str(), tb, cut, false, badTex);
        bad("junk.ctex", tb, tb.size(), true, badTex);
        badTex.push_back((dir / "missing.ctex").string());
        fluxMesh = (dir / "flux.cmesh").string();
        writeCube(fluxMesh, 3.0f);
        fluxBytes = readAll(fluxMesh);
    }
    ~Fixtures() { std::error_code ec; fs::remove_all(dir, ec); }
};

// Rewrites the flux mesh, whole and cut, while the engine loads it.
struct Flux {
    std::atomic<bool> stop{false};
    std::thread t;
    Flux(const Fixtures& fx) {
        t = std::thread([this, &fx] {
            std::mt19937 rng(7);
            while (!stop.load()) {
                writeAll(fx.fluxMesh, fx.fluxBytes, rng() % 2 ? fx.fluxBytes.size() : rng() % fx.fluxBytes.size());
                std::this_thread::sleep_for(std::chrono::microseconds(200));
            }
            writeAll(fx.fluxMesh, fx.fluxBytes, fx.fluxBytes.size());
        });
    }
    ~Flux() { stop = true; t.join(); }
};

struct Timer {
    EngTimer h = 0;
    double seconds = 0;
    bool repeat = false;
    uint64_t steps = 0;     // unpaused steps since made
    uint64_t taken = 0;     // fires taken
};

struct Life {
    int life, op = 0;
    std::mt19937 rng;
    const Fixtures& fx;
    EngEngine* e = nullptr;
    EngWorld* w = nullptr;
    EngineRuntime* rt = nullptr;
    EngComponent cT = 0, cM = 0;
    bool paused = false;

    std::map<std::string, std::pair<uint32_t, int>> syncMesh;   // path -> (handle, holds)
    std::set<std::string> requested;                            // background, not yet seen loaded
    std::map<std::string, uint32_t> gotMesh, gotTex;            // background, loaded, held once
    std::set<std::string> badRequested;
    std::vector<Timer> timers;
    std::vector<EngTimer> ended;
    std::vector<EngEntity> ents;

    // The C API stream's copy: entity -> present.
    EngChangeStream stream = 0;
    std::set<EngEntity> copy;
    std::map<EngEntity, EngEntity> parentOf;

    Life(int l, uint32_t seed, const Fixtures& f) : life(l), rng(seed), fx(f) {}

    uint32_t rnd(uint32_t n) { return n ? std::uniform_int_distribution<uint32_t>(0, n - 1)(rng) : 0; }
    bool chance(uint32_t pct) { return rnd(100) < pct; }
    template <class C> auto pickOf(C& c) { auto it = c.begin(); std::advance(it, rnd(uint32_t(c.size()))); return it; }

    void expect(EngResult r, EngResult want, const char* what) {
        ++g_counts[what];
        if (r == ENG_ERROR_INTERNAL) fail(life, op, std::string(what) + ": ENG_ERROR_INTERNAL");
        else if (r != want) fail(life, op, std::string(what) + ": " + std::to_string(r) + ", wanted " + std::to_string(want));
        if (r != ENG_OK && !*engGetLastErrorMessage()) fail(life, op, std::string(what) + ": an error with no message");
    }
    void refused(EngResult r, const char* what) {   // any error but INTERNAL, with a message
        ++g_counts[what];
        if (r == ENG_OK) fail(life, op, std::string(what) + ": accepted");
        else if (r == ENG_ERROR_INTERNAL) fail(life, op, std::string(what) + ": ENG_ERROR_INTERNAL");
        else if (!*engGetLastErrorMessage()) fail(life, op, std::string(what) + ": refused with no message");
    }

    bool begin() {
        EngEngineDesc d = ENG_INIT(EngEngineDesc);
        d.api_version = ENG_API_VERSION;
        d.app_name = "capi_headless_torture_test";
        d.pacing = ENG_PACING_HOST;
        if (engCreateEngine(&d, &e) != ENG_OK) { fail(life, 0, "engCreateEngine"); return false; }
        rt = engInternalRuntime(e);
        if (engCreateWorld(e, nullptr, &w) != ENG_OK) { fail(life, 0, "engCreateWorld"); return false; }
        cT = engFindComponent(w, "core.Transform");
        cM = engFindComponent(w, "core.MeshRenderer");
        if (rt->assetService().uploads()) fail(life, 0, "a headless engine with uploads on");
        expect(engSubscribeChanges(w, cT, &stream), ENG_OK, "subscribe core.Transform");
        drainStream();
        return true;
    }

    uint32_t meshCount() {
        EngAssetCounts c = ENG_INIT(EngAssetCounts);
        expect(engGetAssetCounts(w, &c), ENG_OK, "engGetAssetCounts");
        return c.meshes;
    }
    bool cpuMesh(uint32_t h) {
        const Mesh* m = rt->ctx().assets.meshRecord(MeshHandle{h});
        return m && !m->vbh.valid() && !m->ibh.valid() && m->hasBounds() && m->indexCount == 36;
    }
    bool cpuTex(uint32_t h) {
        const Texture* t = rt->ctx().textures.textureRecord(TextureHandle{h});
        return t && !t->handle.valid() && t->width > 0;
    }

    void step(int n = 1) {
        for (int i = 0; i < n; ++i) {
            EngStepInfo si = ENG_INIT(EngStepInfo);
            expect(engStepWithDelta(e, 1.0 / 60.0, &si), ENG_OK, "engStepWithDelta");
            if (!paused)
                for (Timer& t : timers) t.steps += si.simulation_steps;
            if (paused && si.simulation_steps) fail(life, op, "a step ran while paused");
        }
    }

    // ── assets ──
    void assets() {
        const uint32_t r = rnd(100);
        if (r < 22) {   // load now: the first four good meshes, the bad, the flux
            const bool good = chance(75);
            const std::string p = good ? fx.goodMesh[rnd(4)] : chance(15) ? fx.fluxMesh : fx.badMesh[rnd(uint32_t(fx.badMesh.size()))];
            uint32_t h = 0;
            const EngResult res = engLoadMesh(w, p.c_str(), &h);
            if (p == fx.fluxMesh) {   // whole or cut, as the other thread left it
                if (res == ENG_OK) { if (!cpuMesh(h)) fail(life, op, "the flux mesh loaded with GPU buffers"); engUnloadMesh(w, h); }
                else refused(res, "engLoadMesh (flux, cut)");
                ++g_counts["flux loads"];
                return;
            }
            if (!good) {
                expect(res, ENG_ERROR_NOT_FOUND, "engLoadMesh (bad)");
                if (h) fail(life, op, "a refused load gave a handle");
                return;
            }
            expect(res, ENG_OK, "engLoadMesh");
            if (!h || !cpuMesh(h)) fail(life, op, "a loaded mesh with GPU buffers, or no record");
            auto& [held, holds] = syncMesh[p];
            if (holds && held != h) fail(life, op, "the same path loaded twice: two handles");
            held = h;
            ++holds;
        } else if (r < 34) {   // unload one hold
            if (syncMesh.empty()) return;
            auto it = pickOf(syncMesh);
            expect(engUnloadMesh(w, it->second.first), ENG_OK, "engUnloadMesh");
            if (--it->second.second == 0) syncMesh.erase(it);
        } else if (r < 42) {   // a texture now
            const bool good = chance(70);
            const std::string p = good ? fx.goodTex[rnd(2)] : fx.badTex[rnd(uint32_t(fx.badTex.size()))];
            uint32_t h = 0;
            const EngResult res = engLoadTexture(w, p.c_str(), &h);
            if (good) {
                expect(res, ENG_OK, "engLoadTexture");
                if (!cpuTex(h)) fail(life, op, "a loaded texture with a GPU texture, or no size");
                if (chance(50)) expect(engUnloadTexture(w, h), ENG_OK, "engUnloadTexture (cache-held)");
            } else {
                expect(res, ENG_ERROR_NOT_FOUND, "engLoadTexture (bad)");
            }
        } else if (r < 56) {   // request: the last four good meshes, or bad ones
            const bool good = chance(75);
            const std::string p = good ? fx.goodMesh[4 + rnd(4)] : fx.badMesh[rnd(uint32_t(fx.badMesh.size()))];
            expect(engRequestMesh(w, p.c_str()), ENG_OK, "engRequestMesh");
            if (good && !gotMesh.count(p)) requested.insert(p);
            if (!good) badRequested.insert(p);
        } else if (r < 62) {   // request a texture
            const bool good = chance(75);
            const std::string p = good ? fx.goodTex[2 + rnd(2)] : fx.badTex[rnd(uint32_t(fx.badTex.size()))];
            expect(engRequestTexture(w, p.c_str()), ENG_OK, "engRequestTexture");
            if (good && !gotTex.count(p)) requested.insert(p);
            if (!good) badRequested.insert(p);
        } else if (r < 76) {   // poll
            poll();
        } else if (r < 84) {   // let a background one go
            if (!gotMesh.empty() && chance(60)) {
                auto it = pickOf(gotMesh);
                expect(engUnloadMesh(w, it->second), ENG_OK, "engUnloadMesh (background)");
                uint32_t again = 1;
                expect(engGetLoadedMesh(w, it->first.c_str(), &again), ENG_OK, "engGetLoadedMesh after unload");
                if (again) fail(life, op, "an unloaded background mesh still reported loaded");
                gotMesh.erase(it);
            } else if (!gotTex.empty()) {
                auto it = pickOf(gotTex);
                expect(engUnloadTexture(w, it->second), ENG_OK, "engUnloadTexture (background)");
                gotTex.erase(it);
            }
        } else if (r < 92) {   // an entity drawing a held mesh
            if (syncMesh.empty()) return;
            EngEntity en = 0;
            expect(engCreateEntity(w, nullptr, &en), ENG_OK, "engCreateEntity");
            EngTransform t{{float(rnd(10)), 0, 0}, {0, 0, 0, 1}, {1, 1, 1}};
            expect(engAddComponent(w, en, cT, &t, sizeof t), ENG_OK, "engAddComponent Transform");
            EngMeshRenderer mr{pickOf(syncMesh)->second.first, 0};
            expect(engAddComponent(w, en, cM, &mr, sizeof mr), ENG_OK, "engAddComponent MeshRenderer");
            ents.push_back(en);
        } else {
            step(1 + int(rnd(3)));
        }
    }

    void poll() {
        for (auto it = requested.begin(); it != requested.end();) {
            const bool mesh = it->size() > 6 && it->compare(it->size() - 6, 6, ".cmesh") == 0;
            uint32_t h = 0;
            expect(mesh ? engGetLoadedMesh(w, it->c_str(), &h) : engGetLoadedTexture(w, it->c_str(), &h), ENG_OK,
                   "engGetLoaded*");
            if (h) {
                if (mesh ? !cpuMesh(h) : !cpuTex(h)) fail(life, op, "a background asset with a GPU object");
                if (engIsAssetLoading(w, it->c_str())) fail(life, op, "loaded, and still loading");
                (mesh ? gotMesh : gotTex)[*it] = h;
                it = requested.erase(it);
            } else {
                ++it;
            }
        }
        for (const std::string& p : badRequested) {
            uint32_t h = 0;
            if ((p.find(".cmesh") != std::string::npos ? engGetLoadedMesh(w, p.c_str(), &h) : engGetLoadedTexture(w, p.c_str(), &h)) == ENG_OK && h)
                fail(life, op, "a bad file reported loaded: " + p);
        }
    }

    // Steps until nothing requested is loading; every good one loaded, every bad one not.
    void settle() {
        for (int i = 0; i < 600; ++i) {
            bool loading = false;
            for (const std::string& p : requested) loading |= engIsAssetLoading(w, p.c_str()) == ENG_TRUE;
            for (const std::string& p : badRequested) loading |= engIsAssetLoading(w, p.c_str()) == ENG_TRUE;
            poll();
            if (!loading && requested.empty()) break;
            step();
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        poll();
        for (const std::string& p : requested) fail(life, op, "requested, never loaded, not loading: " + p);
        requested.clear();
        for (const std::string& p : badRequested)
            if (engIsAssetLoading(w, p.c_str())) fail(life, op, "a bad file still loading after 600 steps: " + p);
        badRequested.clear();
    }

    // ── timers ──
    void timersOp() {
        const uint32_t r = rnd(100);
        if (r < 25) {
            Timer t;
            t.repeat = chance(50);
            t.seconds = chance(20) ? 0.001 + 0.002 * rnd(5) : 0.01 * (1 + rnd(40));
            if (!t.repeat && chance(10)) t.seconds = 0;
            expect(engCreateTimer(w, t.seconds, t.repeat ? ENG_TRUE : ENG_FALSE, &t.h), ENG_OK, "engCreateTimer");
            timers.push_back(t);
        } else if (r < 32) {   // refused: negative, NaN, infinite, a repeat of 0
            EngTimer h = 0;
            const double bad[] = {-1.0, std::nan(""), std::numeric_limits<double>::infinity(), 0.0, 0.0005};
            const int k = int(rnd(5));
            refused(engCreateTimer(w, bad[k], k >= 3 ? ENG_TRUE : EngBool(rnd(2)), &h), "engCreateTimer (bad)");
            if (h) fail(life, op, "a refused timer gave a handle");
        } else if (r < 60) {   // take
            if (timers.empty()) return;
            const size_t i = rnd(uint32_t(timers.size()));
            Timer& t = timers[i];
            uint32_t fires = 0;
            expect(engTakeTimerFires(w, t.h, &fires), ENG_OK, "engTakeTimerFires");
            t.taken += fires;
            const double due = double(t.steps) / 60.0 / (t.seconds > 0 ? t.seconds : 1e-9);
            if (t.repeat) {
                if (double(t.taken) > due + 1.0 || double(t.taken) < due - 1.0) {
                    char b[160];
                    std::snprintf(b, sizeof b, "a %.3f s timer: %llu fires after %llu steps", t.seconds,
                                  (unsigned long long)t.taken, (unsigned long long)t.steps);
                    fail(life, op, b);
                }
            } else {
                if (t.taken > 1) fail(life, op, "a one-shot fired twice");
                const double stepsDue = t.seconds * 60.0;
                if (t.taken == 0 && double(t.steps) > stepsDue + 1.5) fail(life, op, "a one-shot overdue");
                if (t.taken == 1 && double(t.steps) + 1.5 < stepsDue) fail(life, op, "a one-shot early");
                if (t.taken == 1) {   // ended by the take
                    ended.push_back(t.h);
                    timers.erase(timers.begin() + long(i));
                }
            }
        } else if (r < 66) {   // remaining
            if (timers.empty()) return;
            double rem = -1;
            expect(engGetTimerRemaining(w, pickOf(timers)->h, &rem), ENG_OK, "engGetTimerRemaining");
            if (!(rem >= 0 && rem <= 0.5)) fail(life, op, "remaining out of range: " + std::to_string(rem));
        } else if (r < 74) {   // destroy
            if (timers.empty()) return;
            const size_t i = rnd(uint32_t(timers.size()));
            expect(engDestroyTimer(w, timers[i].h), ENG_OK, "engDestroyTimer");
            ended.push_back(timers[i].h);
            timers.erase(timers.begin() + long(i));
        } else if (r < 80) {   // an ended handle is STALE, never another's
            if (ended.empty()) return;
            uint32_t fires = 0;
            expect(engTakeTimerFires(w, *pickOf(ended), &fires), ENG_ERROR_STALE_HANDLE, "engTakeTimerFires (ended)");
            expect(engDestroyTimer(w, *pickOf(ended)), ENG_ERROR_STALE_HANDLE, "engDestroyTimer (ended)");
        } else if (r < 86) {
            paused = !paused;
            expect(engSetSimulationPaused(w, paused ? ENG_TRUE : ENG_FALSE), ENG_OK, "engSetSimulationPaused");
            if ((engIsSimulationPaused(w) == ENG_TRUE) != paused) fail(life, op, "paused, and says otherwise");
        } else {
            step(1 + int(rnd(chance(10) ? 60 : 4)));
        }
    }

    // ── names ──
    void names() {
        std::string n;
        const uint32_t kind = rnd(4);
        const uint32_t len = 1 + rnd(kind == 3 ? 600 : 24);
        for (uint32_t i = 0; i < len; ++i) {
            if (kind == 0) n += char('a' + rnd(26));
            else if (kind == 1) { static const char* const kWords[] = {"é", "日本", "🙂", "ß", "x"}; n += kWords[rnd(5)]; }
            else n += char(1 + rnd(255));   // anything but NUL
        }
        const bool utf8 = validUtf8(n);
        EngEntity en = 0;
        const EngResult r = engCreateEntity(w, n.c_str(), &en);
        if (utf8) {
            expect(r, ENG_OK, "engCreateEntity (UTF-8 name)");
            if (r == ENG_OK) {
                const EngEntity f = engFindEntity(w, n.c_str());
                if (!f) fail(life, op, "a named entity not found by its name");
                ents.push_back(en);
            }
        } else {
            refused(r, "engCreateEntity (not UTF-8)");
            if (en) fail(life, op, "a refused name made an entity");
            EngEntity some = ents.empty() ? 0 : *pickOf(ents);
            if (some && engIsEntityAlive(w, some)) refused(engSetEntityName(w, some, n.c_str()), "engSetEntityName (not UTF-8)");
        }
    }
    static bool validUtf8(const std::string& s) {
        size_t i = 0;
        while (i < s.size()) {
            const unsigned char c = (unsigned char)s[i];
            size_t n = c < 0x80 ? 1 : (c >> 5) == 6 ? 2 : (c >> 4) == 14 ? 3 : (c >> 3) == 30 ? 4 : 0;
            if (!n || i + n > s.size()) return false;
            uint32_t cp = n == 1 ? c : n == 2 ? (c & 0x1F) : n == 3 ? (c & 0x0F) : (c & 0x07);
            for (size_t k = 1; k < n; ++k) {
                const unsigned char d = (unsigned char)s[i + k];
                if ((d >> 6) != 2) return false;
                cp = (cp << 6) | (d & 0x3F);
            }
            if ((n == 2 && cp < 0x80) || (n == 3 && cp < 0x800) || (n == 4 && cp < 0x10000) || cp > 0x10FFFF ||
                (cp >= 0xD800 && cp <= 0xDFFF))
                return false;
            i += n;
        }
        return true;
    }

    // ── a Transform stream through the C API ──
    void streamOp() {
        const uint32_t r = rnd(100);
        if (r < 30 || ents.size() < 5) {
            EngEntity en = 0;
            expect(engCreateEntity(w, nullptr, &en), ENG_OK, "engCreateEntity");
            EngTransform t{{0, float(rnd(9)), 0}, {0, 0, 0, 1}, {1, 1, 1}};
            if (chance(80)) expect(engAddComponent(w, en, cT, &t, sizeof t), ENG_OK, "engAddComponent Transform");
            ents.push_back(en);
        } else if (r < 50) {
            const EngEntity en = *pickOf(ents);
            if (!engIsEntityAlive(w, en) || !engHasComponent(w, en, cT)) return;
            EngTransform t{{float(rnd(50)), 1, 2}, {0, 0, 0, 1}, {1, 1, 1}};
            expect(engSetComponent(w, en, cT, &t, sizeof t), ENG_OK, "engSetComponent Transform");
        } else if (r < 62) {
            const EngEntity a = *pickOf(ents), b = *pickOf(ents);
            if (!engIsEntityAlive(w, a) || !engIsEntityAlive(w, b) || a == b) return;
            for (EngEntity x = b; x; x = engGetEntityParent(w, x)) if (x == a) return;   // no cycles
            expect(engSetEntityParent(w, a, chance(80) ? b : 0), ENG_OK, "engSetEntityParent");
        } else if (r < 74) {
            const EngEntity en = *pickOf(ents);
            if (!engIsEntityAlive(w, en)) return;
            expect(engDestroyEntity(w, en), ENG_OK, "engDestroyEntity");
            if (engIsEntityAlive(w, en)) fail(life, op, "destroyed, and alive");
        } else if (r < 78) {
            const EngEntity en = *pickOf(ents);
            if (engIsEntityAlive(w, en) && engHasComponent(w, en, cT))
                expect(engRemoveComponent(w, en, cT), ENG_OK, "engRemoveComponent Transform");
        } else {
            drainStream();
        }
        if (ents.size() > 3000) ents.erase(ents.begin(), ents.begin() + 1000);
    }

    void drainStream() {
        EngChange buf[17];
        for (int guard = 0; guard < 100000; ++guard) {
            uint32_t n = 1 + rnd(17);
            const uint32_t cap = n;
            const EngResult res = engReadChanges(w, stream, buf, &n);
            expect(res, ENG_OK, "engReadChanges");
            if (res != ENG_OK) return;
            for (uint32_t i = 0; i < n; ++i) {
                const EngEntity en = buf[i].entity;
                const bool has = engIsEntityAlive(w, en) && engHasComponent(w, en, cT);
                const bool held = copy.count(en) != 0;
                if (buf[i].kind == ENG_CHANGE_ADDED) { if (held || !has) fail(life, op, "stream: ADDED, held or gone"); copy.insert(en); }
                else if (buf[i].kind == ENG_CHANGE_CHANGED) { if (!held || !has) fail(life, op, "stream: CHANGED, not held or gone"); }
                else { if (!held || has) fail(life, op, "stream: REMOVED, not held or still there"); copy.erase(en); }
                ++g_counts["stream changes read"];
            }
            if (n < cap) break;
        }
        // The copy is the world's set of entities with a Transform.
        size_t want = 0;
        bool missing = false;
        for (EngEntity en : ents)
            if (engIsEntityAlive(w, en) && engHasComponent(w, en, cT)) { ++want; missing |= !copy.count(en); }
        size_t heldLive = 0;
        for (EngEntity en : copy) heldLive += engIsEntityAlive(w, en) && engHasComponent(w, en, cT);
        if (missing || heldLive != copy.size()) fail(life, op, "stream: the copy is not the world after a drain");
        (void)want;
    }

    // ── garbage in ──
    void garbage() {
        // Not alive: random 64 bits, or a small index under a generation it
        // does not have (often a recycled entity's: those are drawn again).
        EngEntity bogus = 0;
        for (int tries = 0; tries < 64 && (!bogus || engIsEntityAlive(w, bogus)); ++tries)
            bogus = chance(50) ? EngEntity(rng()) << 32 | rng() : EngEntity(0xFFFFFFFFull) + rnd(1000);
        if (engIsEntityAlive(w, bogus)) return;
        const EngComponent badC = chance(50) ? 0 : EngComponent(rng());
        EngTransform t{};
        uint8_t big[64] = {};
        switch (rnd(14)) {
        case 0: {
            const bool wasAlive = engIsEntityAlive(w, bogus) == ENG_TRUE;
            const EngResult r = engDestroyEntity(w, bogus);
            if (wasAlive) { ++g_counts["engDestroyEntity (a random id that was live)"]; break; }
            if (r == ENG_OK) {
                char b[96];
                std::snprintf(b, sizeof b, "engDestroyEntity accepted %016llx, not alive before", (unsigned long long)bogus);
                fail(life, op, b);
            }
            refused(r, "engDestroyEntity (bogus)");
            break;
        }
        case 1: refused(engAddComponent(w, bogus, cT, &t, sizeof t), "engAddComponent (bogus entity)"); break;
        case 2: { EngEntity en = 0; engCreateEntity(w, nullptr, &en); ents.push_back(en);
                  refused(engAddComponent(w, en, badC ? badC : 1, &t, sizeof t), "engAddComponent (bad component)"); break; }
        case 3: { if (ents.empty()) break; const EngEntity en = *pickOf(ents);
                  uint32_t size = 1 + rnd(63);
                  if (size == sizeof t) size = 7;
                  if (engIsEntityAlive(w, en)) refused(engAddComponent(w, en, cT, big, size), "engAddComponent (wrong size)"); break; }
        case 4: refused(engGetComponent(w, bogus, cT, &t, sizeof t), "engGetComponent (bogus)"); break;
        case 5: refused(engSetEntityParent(w, bogus, bogus), "engSetEntityParent (bogus)"); break;
        case 6: refused(engLoadMesh(w, nullptr, nullptr), "engLoadMesh (NULL)"); break;
        case 7: refused(engUnloadMesh(w, 0xFFFFFF00u + rnd(200)), "engUnloadMesh (never loaded)"); break;
        case 8: refused(engUnloadTexture(w, 0xFFFFFF00u + rnd(200)), "engUnloadTexture (never loaded)"); break;
        case 9: refused(engReadChanges(w, EngChangeStream(0xDEAD0000u + rnd(100)), nullptr, nullptr), "engReadChanges (bogus)"); break;
        case 10: refused(engCreateEntity(w, nullptr, nullptr), "engCreateEntity (NULL out)"); break;
        case 11: { uint32_t f = 0; refused(engTakeTimerFires(w, EngTimer(0xABC00000u + rnd(100)), &f), "engTakeTimerFires (bogus)"); break; }
        case 12: { EngAssetCounts c{}; refused(engGetAssetCounts(w, &c), "engGetAssetCounts (no struct_size)"); break; }
        case 13: refused(engSetComponent(w, bogus, badC, nullptr, 0), "engSetComponent (all bad)"); break;
        }
    }

    // Ids that are not entities: a pair's bit, id flags, a live entity's index
    // under another generation, all ones. Every entity call refuses each, and
    // the live entities beside them are untouched.
    void notEntities() {
        EngEntity a = 0, b = 0;
        engCreateEntity(w, "probe-a", &a);
        engCreateEntity(w, "probe-b", &b);
        engSetEntityParent(w, b, a);
        EngTransform t{{1, 2, 3}, {0, 0, 0, 1}, {1, 1, 1}};
        engAddComponent(w, a, cT, &t, sizeof t);
        const EngEntity lo = a & 0xFFFFFFFFull;
        const EngEntity ids[] = {0xb00a64827e73b014ull, (1ull << 63) | lo, (1ull << 63) | (lo << 32) | lo,
                                 (1ull << 60) | a, (1ull << 59) | a, (1ull << 56) | a, a ^ (7ull << 32),
                                 0xFFFFFFFFFFFFFFFFull, 0x00000000FFFFFFFFull, (lo << 32) | lo};
        for (EngEntity id : ids) {
            if (id == a || id == b) continue;
            char what[96];
            std::snprintf(what, sizeof what, "%016llx", (unsigned long long)id);
            if (engIsEntityAlive(w, id)) fail(life, op, std::string("not an entity, and alive: ") + what);
            refused(engDestroyEntity(w, id), "engDestroyEntity (not an entity)");
            refused(engAddComponent(w, id, cT, &t, sizeof t), "engAddComponent (not an entity)");
            EngTransform got{};
            refused(engGetComponent(w, id, cT, &got, sizeof got), "engGetComponent (not an entity)");
            refused(engSetEntityParent(w, id, a), "engSetEntityParent (not an entity)");
            refused(engSetEntityParent(w, b, id), "engSetEntityParent (to not an entity)");
            refused(engSetEntityName(w, id, "x"), "engSetEntityName (not an entity)");
            EngEntity clone = 0;
            refused(engCloneEntity(w, id, nullptr, &clone), "engCloneEntity (not an entity)");
            if (clone) fail(life, op, std::string("a clone of not an entity: ") + what);
            if (engGetEntityParent(w, id)) fail(life, op, std::string("not an entity has a parent: ") + what);
            if (!engIsEntityAlive(w, a) || !engIsEntityAlive(w, b) || engGetEntityParent(w, b) != a ||
                engGetComponent(w, a, cT, &got, sizeof got) != ENG_OK || got.position.y != 2.0f)
                fail(life, op, std::string("a call on not an entity touched a live one: ") + what);
        }
        engDestroyEntity(w, a);   // b with it
    }

    void run(int ops) {
        if (!begin()) return;
        notEntities();
        Flux flux(fx);
        const uint32_t baseline = meshCount();
        for (op = 0; op < ops && g_failures < 30; ++op) {
            const uint32_t r = rnd(100);
            if (r < 40) assets();
            else if (r < 60) timersOp();
            else if (r < 68) names();
            else if (r < 90) streamOp();
            else garbage();
            if (chance(1)) drainStream();
        }
        // Everything let go: the mesh count is back where it started.
        paused = false;
        engSetSimulationPaused(w, ENG_FALSE);
        settle();
        for (EngEntity en : ents) if (engIsEntityAlive(w, en)) engDestroyEntity(w, en);
        for (auto& [p, hh] : syncMesh) for (int i = 0; i < hh.second; ++i) expect(engUnloadMesh(w, hh.first), ENG_OK, "engUnloadMesh (end)");
        for (auto& [p, h] : gotMesh) expect(engUnloadMesh(w, h), ENG_OK, "engUnloadMesh (end, background)");
        step(2);
        const uint32_t after = meshCount();
        if (after != baseline) fail(life, op, "meshes after every unload: " + std::to_string(after) + ", at the start " + std::to_string(baseline));
        // The end with work in flight: requests made, a timer, a stream, then
        // the world and the engine destroyed without draining.
        for (const std::string& p : fx.goodMesh) engRequestMesh(w, p.c_str());
        for (const std::string& p : fx.goodTex) engRequestTexture(w, p.c_str());
        EngTimer t = 0;
        engCreateTimer(w, 0.05, ENG_TRUE, &t);
        if (chance(50)) expect(engDestroyWorld(w), ENG_OK, "engDestroyWorld (in flight)");
        expect(engDestroyEngine(e), ENG_OK, "engDestroyEngine (in flight)");
    }
};

}  // namespace

int main(int argc, char** argv) {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    const bool quick = argc > 1 && std::strcmp(argv[1], "quick") == 0;
    const int lives = quick ? 3 : argc > 1 ? std::atoi(argv[1]) : 30;
    const int ops = quick ? 2000 : argc > 2 ? std::atoi(argv[2]) : 20000;
    std::printf("capi_headless_torture_test: %d lives x %d operations\n", lives, ops);
    for (int i = 0; i < lives && g_failures < 30; ++i) {
        const uint32_t seed = 0xA11CEu + uint32_t(i) * 15485863u;
        Fixtures fx(seed);
        Life l(i, seed, fx);
        l.run(ops);
    }
    std::printf("capi_headless_torture_test: calls made:\n");
    for (auto& [what, n] : g_counts) std::printf("    %8llu  %s\n", (unsigned long long)n, what.c_str());
    if (g_failures) {
        std::printf("capi_headless_torture_test: %d FAILURE(S)\n", g_failures);
        return 1;
    }
    std::printf("capi_headless_torture_test: all passed\n");
    return 0;
}
