// ── eng_renderer_contract_window_torture_test — a game's window, abused ──────
// A C API engine with a window drawing through forward-bgfx behind the
// renderer contract (WO-099 slices 5-12), the way a game drives it, at
// random for thousands of steps:
//
//   world    cubes made, moved, reparented, destroyed with their children,
//            their MeshRenderer taken and given; the camera taken and given;
//            the world destroyed and made again, the engine too
//   UI       screen frames built or not; images made to the limit (64) and
//            past it, bad ones refused, destroyed
//   panels   made to the limit (4) and past it, sizes and scales in and out
//            of range, frames built, their surfaces read back holding
//            libgui's background, destroyed (the surface with them)
//   window   resized (tiny to large), moved, retitled, between any two steps
//
// Every step: ENG_OK and no frame dropped. A UI's atlas is uploaded once and
// kept until the UI ends (contract 8): a panel built again uploads nothing,
// and the renderer never holds more atlases than UIs it was given that live. Every so often the renderer's copy
// of the world is checked against the world: k cubes added put exactly k
// cubes' triangles into its next frames and taking them away takes them out;
// with no camera no view is drawn. Needs a display (label gui); 77 without.
//
//   eng_renderer_contract_window_torture_test quick        1 200 steps
//   eng_renderer_contract_window_torture_test <steps> [seed]
#include <eng/engine.h>

#include "capi/eng_internal.h"
#include "render/bgfx_renderer_provider.h"
#include "runtime/renderer_driver.h"
#include "runtime/runtime.h"
#include "runtime/ui/game_ui.h"

#include <libgui.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <random>
#include <string>
#include <vector>

namespace {

int g_failures = 0;
std::map<std::string, uint64_t> g_counts;

struct Torture {
    std::mt19937 rng;
    int step = 0;
    EngEngine* e = nullptr;
    EngWindow win = 0;
    EngWorld* w = nullptr;
    EngineRuntime* rt = nullptr;
    EngComponent cT = 0, cM = 0, cL = 0, cC = 0;
    uint32_t cubeMesh = 0, planeMesh = 0;
    EngEntity camera = 0, sun = 0;
    bool hasCamera = true;
    EngTransform eye{{0, 0, 6}, {0, 0, 0, 1}, {1, 1, 1}};
    float wiggle = 0;
    std::vector<EngEntity> cubes;
    std::vector<EngUiImage> images;
    struct Panel { EngUiPanel id; uint32_t material; EngEntity plane; float w, h, scale; bool built; };
    std::vector<Panel> panels;
    uint64_t perCube = 0;   // one cube's triangles in a frame, learned at the start
    uint64_t lifeStart = 0;

    explicit Torture(uint32_t seed) : rng(seed) {}

    uint32_t rnd(uint32_t n) { return n ? std::uniform_int_distribution<uint32_t>(0, n - 1)(rng) : 0; }
    bool chance(uint32_t pct) { return rnd(100) < pct; }
    float rf(float a, float b) { return a + (b - a) * float(rnd(10001)) / 10000.0f; }

    // A covered window (SDL3 reports it: another window on top, as other GUI
    // tests' windows are in a parallel ctest run) is drawn into by nobody: the
    // runtime skips its frame by design (WindowState::unseen, WO-061). A check
    // that ran while it was, or a few steps after, says nothing about the
    // renderer, so it is counted, not failed. A runtime that believed its
    // window covered all the time would pass every check that way: more than
    // a tenth of the steps covered fails the run (see the end).
    int lastCovered = -1000;
    uint64_t coveredSteps = 0, frames = 0;   // frames: engine steps taken
    bool coveredNow() {
        WindowState st;
        return rt && rt->platform().windowState(st) && st.unseen();
    }
    void fail(const std::string& what) {
        if (step - lastCovered < 40) { ++g_counts["a check skipped: the window was covered"]; return; }
        if (g_failures < 30) std::printf("  FAIL  step %d: %s (last error: %s)\n", step, what.c_str(), engGetLastErrorMessage());
        ++g_failures;
    }
    void expect(EngResult r, EngResult want, const char* what) {
        ++g_counts[what];
        if (r == ENG_ERROR_INTERNAL) fail(std::string(what) + ": ENG_ERROR_INTERNAL");
        else if (r != want) fail(std::string(what) + ": " + std::to_string(r) + ", wanted " + std::to_string(want));
    }

    // ── an engine, a window, a world ──
    int beginEngine() {
        EngEngineDesc d = ENG_INIT(EngEngineDesc);
        d.api_version = ENG_API_VERSION;
        d.app_name = "eng_renderer_contract_window_torture_test";
        if (engCreateEngine(&d, &e) != ENG_OK) { fail("engCreateEngine"); return 1; }
        EngWindowCapabilities caps = ENG_INIT(EngWindowCapabilities);
        engGetWindowCapabilities(e, &caps);
        if (caps.max_windows == 0) { std::printf("SKIP no display\n"); return 77; }
        EngWindowDesc wd = ENG_INIT(EngWindowDesc);
        wd.title = "torture";
        // On top: the checks need what it draws, and the engine rightly draws
        // nothing into a window other windows cover (SDL3 reports it; GLFW
        // never did). Moved and resized under a developer's other windows it
        // stopped drawing, and every check after failed (2026-12-15).
        wd.flags |= ENG_WINDOW_ALWAYS_ON_TOP;
        wd.width = 480;
        wd.height = 320;
        if (engCreateWindow(e, &wd, &win) != ENG_OK) { std::printf("SKIP no window: %s\n", engGetLastErrorMessage()); return 77; }
        engSetPrimaryWindow(e, win);
        rt = engInternalRuntime(e);
        // Vsync off (the renderer's "present" part): each step presents, and
        // waiting for the display made a step one refresh, 100 000 steps
        // 758 s on a 120 Hz screen. The checks are what is drawn, not when.
        // A world made again keeps it (the runtime gives it to each renderer).
        rt->setVsync(false);
        return beginWorld() ? 0 : 1;
    }

    bool beginWorld() {
        cubes.clear();
        images.clear();
        panels.clear();
        const EngResult r = engCreateWorld(e, nullptr, &w);
        expect(r, ENG_OK, "engCreateWorld");
        if (r != ENG_OK) return false;
        if (!rt->rendererBehindContract() || !rt->rendererDriver() || rt->assetService().uploads())
            fail("a world with a window, and forward-bgfx not made over it, or uploads on");
        if (!rt->rendererDriver()) return false;
        if (GameUi* ui = rt->gameUi(); !ui || ui->holdsIRenderer())
            fail("the game UI behind the contract holds an IRenderer, or there is none");
        cT = engFindComponent(w, "core.Transform");
        cM = engFindComponent(w, "core.MeshRenderer");
        cL = engFindComponent(w, "core.Light");
        cC = engFindComponent(w, "core.Camera");
        engGetPrimitiveMesh(w, ENG_PRIMITIVE_CUBE, &cubeMesh);
        engGetPrimitiveMesh(w, ENG_PRIMITIVE_PLANE, &planeMesh);
        const EngTransform at{{0, 3, 0}, {0, 0, 0, 1}, {1, 1, 1}};
        engCreateEntity(w, "sun", &sun);
        engAddComponent(w, sun, cT, &at, sizeof at);
        engAddComponent(w, sun, cL, nullptr, 0);
        engCreateEntity(w, "camera", &camera);
        engAddComponent(w, camera, cT, &eye, sizeof eye);
        engAddComponent(w, camera, cC, nullptr, 0);
        hasCamera = true;
        return true;
    }

    // The handle goes, and the panels and images made through it; the
    // world's entities stay (eng_world.h), so ours are destroyed first, or
    // the next world would start with this one's camera.
    void endWorld(bool clear = true) {
        if (clear) {
            for (EngEntity c : cubes) if (engIsEntityAlive(w, c)) engDestroyEntity(w, c);
            for (const Panel& p : panels) if (engIsEntityAlive(w, p.plane)) engDestroyEntity(w, p.plane);
            engDestroyEntity(w, camera);
            engDestroyEntity(w, sun);
        }
        const std::vector<EngUiImage> heldImages = images;
        const std::vector<Panel> heldPanels = panels;
        expect(engDestroyWorld(w), ENG_OK, "engDestroyWorld");
        w = nullptr;
        if (!clear) return;
        // Made again: none of the old world's panels or images is known.
        if (!beginWorld()) return;
        for (EngUiImage im : heldImages) expect(engUiDestroyImage(w, im), ENG_ERROR_NOT_FOUND, "engUiDestroyImage (an ended world's)");
        for (const Panel& p : heldPanels) expect(engUiDestroyPanel(w, p.id), ENG_ERROR_NOT_FOUND, "engUiDestroyPanel (an ended world's)");
    }

    // ── a step: something changed each time, so a frame is drawn ──
    void stepOnce() {
        wiggle = wiggle > 0 ? -0.001f : 0.001f;   // back and forth, never away
        EngTransform t = eye;
        t.position.x += wiggle;
        if (hasCamera) engSetComponent(w, camera, cT, &t, sizeof t);
        else engSetComponent(w, sun, cT, &t, sizeof t);
        EngStepInfo si = ENG_INIT(EngStepInfo);
        expect(engStepWithDelta(e, 1.0 / 60.0, &si), ENG_OK, "engStepWithDelta");
        ++frames;
        if (coveredNow()) { lastCovered = step; ++coveredSteps; }
        if (rt->contractFrameDropped()) fail("a frame dropped");
        ++step;
        // Atlases kept: the screen UI's and each built panel's, never more.
        size_t built = 0;
        for (const Panel& p : panels) built += p.built;
        const ForwardBgfxUiAtlases a = atlases();
        if (a.kept > built + 1) {
            fail("the renderer keeps " + std::to_string(a.kept) + " UI atlases; " + std::to_string(built) +
                 " panels built and the screen UI live");
        }
    }
    ForwardBgfxUiAtlases atlases() {
        RendererDriver* d = rt->rendererDriver();
        return d ? forwardBgfxUiAtlases(d->self()) : ForwardBgfxUiAtlases{};
    }
    uint32_t lastPresented = 0;
    void settle() {
        lastPresented = 0;
        for (int i = 0; i < 4; ++i) {
            const uint64_t before = rt->contractFrames();
            stepOnce();
            lastPresented = lastPresented * 10 + uint32_t(rt->contractFrames() - before);
        }
    }

    bool stats(EngRendererFrameStats& fs) {
        RendererDriver* d = rt->rendererDriver();
        if (!d) { fail("no renderer driver"); return false; }
        auto* st = static_cast<const EngRendererStats*>(d->part(ENG_RENDERER_STATS, 1));
        fs = EngRendererFrameStats{};
        fs.struct_size = sizeof fs;
        return st && st->get(d->self(), &fs) == ENG_OK;
    }

    EngEntity makeCube(float x, float y, float z, float s, EngEntity parent = 0) {
        EngEntity c = 0;
        expect(engCreateEntity(w, nullptr, &c), ENG_OK, "engCreateEntity");
        const EngTransform t{{x, y, z}, {0, 0, 0, 1}, {s, s, s}};
        engAddComponent(w, c, cT, &t, sizeof t);
        const EngMeshRenderer mr{cubeMesh, 0};
        engAddComponent(w, c, cM, &mr, sizeof mr);
        if (parent) engSetEntityParent(w, c, parent);
        return c;
    }

    // The renderer's copy of the world against the world: k cubes in the
    // middle of the view add k cubes' triangles, and leave none behind.
    void checkCopy(uint32_t k) {
        ++g_counts["copy checks"];
        EngRendererFrameStats before{}, with{}, after{};
        settle();
        if (!stats(before)) { fail("no stats"); return; }
        if (!hasCamera) {
            if (before.draws != 0) fail("no camera, and a view drawn: " + std::to_string(before.draws) + " (panels " +
                                        std::to_string(panels.size()) + ", camera has it: " +
                                        std::to_string(engHasComponent(w, camera, cC)) + ", frames handed over in the settle " + std::to_string(lastPresented) + ")");
            return;
        }
        if (before.draws != 1) fail("one camera, and " + std::to_string(before.draws) + " views drawn");
        // Where they go: inside what this window shows at their distance (6,
        // a 60 degree lens), which in a window a few pixels wide is a sliver.
        EngWindowInfo wi = ENG_INIT(EngWindowInfo);
        engGetWindowInfo(e, win, &wi);
        const float aspect = wi.height ? float(wi.width) / float(wi.height) : 1.5f;
        const float halfH = 6.0f * std::tan(30.0f * 3.14159265f / 180.0f);
        const float rx = std::min(0.3f, 0.5f * halfH * aspect), ry = std::min(0.3f, 0.5f * halfH);
        std::vector<EngEntity> added;
        EngEntity root = 0;
        uint32_t children = 0;
        for (uint32_t i = 0; i < k; ++i) {   // some parented under the first, which is moved
            const EngEntity p = (i > 0 && chance(30)) ? root : 0;
            const EngEntity c = makeCube(p ? 0.05f : rf(-rx, rx), p ? 0.0f : rf(-ry, ry), 0, p ? 1.0f : 0.1f, p);
            if (i == 0) root = c;
            children += p != 0;
            added.push_back(c);
        }
        EngTransform rt0{{rx / 3, ry / 3, 0}, {0, 0, 0, 1}, {0.1f, 0.1f, 0.1f}};
        engSetComponent(w, root, cT, &rt0, sizeof rt0);
        settle();
        stats(with);
        const uint32_t presentedWith = lastPresented;
        EngRendererFrameStats later{};
        if (with.triangles != before.triangles + perCube * k) {   // a lag, or kept?
            for (int i = 0; i < 3; ++i) settle();
            stats(later);
        }
        // Gone: one destroy takes its children too.
        for (EngEntity c : added)
            if (engIsEntityAlive(w, c)) engDestroyEntity(w, c);
        settle();
        stats(after);
        const uint64_t want = before.triangles + perCube * k;
        if (with.triangles != want) {
            EngWindowInfo wi = ENG_INIT(EngWindowInfo);
            engGetWindowInfo(e, win, &wi);
            std::printf("        window %ux%u (%ux%u pixels, minimised %d, visible %d), frames handed over %u, "
                        "12 steps later %llu triangles\n", wi.width, wi.height, wi.width_pixels, wi.height_pixels,
                        wi.is_minimised, wi.is_visible, presentedWith, (unsigned long long)later.triangles);
            char b[160];
            std::snprintf(b, sizeof b, "%u cubes added (%u children): %llu triangles, wanted %llu (%llu before, %llu a cube)", k, children,
                          (unsigned long long)with.triangles, (unsigned long long)want,
                          (unsigned long long)before.triangles, (unsigned long long)perCube);
            fail(b);
        }
        if (after.triangles != before.triangles) {
            char b[160];
            std::snprintf(b, sizeof b, "%u cubes taken: %llu triangles, wanted %llu as before", k,
                          (unsigned long long)after.triangles, (unsigned long long)before.triangles);
            fail(b);
        }
    }

    // ── the world ──
    void worldOp() {
        const uint32_t r = rnd(100);
        if (r < 30 || cubes.size() < 4) {
            cubes.push_back(makeCube(rf(-3, 3), rf(-2, 2), rf(-4, 0), rf(0.05f, 0.6f)));
        } else if (r < 55) {
            const EngEntity c = cubes[rnd(uint32_t(cubes.size()))];
            if (!engIsEntityAlive(w, c)) return;
            const EngTransform t{{rf(-3, 3), rf(-2, 2), rf(-4, 0)}, {0, 0, 0, 1}, {0.3f, 0.3f, 0.3f}};
            expect(engSetComponent(w, c, cT, &t, sizeof t), ENG_OK, "engSetComponent Transform");
        } else if (r < 65) {
            const EngEntity a = cubes[rnd(uint32_t(cubes.size()))], b = cubes[rnd(uint32_t(cubes.size()))];
            if (!engIsEntityAlive(w, a) || !engIsEntityAlive(w, b) || a == b) return;
            for (EngEntity x = b; x; x = engGetEntityParent(w, x)) if (x == a) return;
            expect(engSetEntityParent(w, a, chance(80) ? b : 0), ENG_OK, "engSetEntityParent");
        } else if (r < 80) {
            const size_t i = rnd(uint32_t(cubes.size()));
            if (engIsEntityAlive(w, cubes[i])) expect(engDestroyEntity(w, cubes[i]), ENG_OK, "engDestroyEntity");
            cubes.erase(cubes.begin() + long(i));
        } else if (r < 92) {
            const EngEntity c = cubes[rnd(uint32_t(cubes.size()))];
            if (!engIsEntityAlive(w, c)) return;
            if (engHasComponent(w, c, cM)) expect(engRemoveComponent(w, c, cM), ENG_OK, "engRemoveComponent MeshRenderer");
            else { const EngMeshRenderer mr{cubeMesh, 0}; expect(engAddComponent(w, c, cM, &mr, sizeof mr), ENG_OK, "engAddComponent MeshRenderer"); }
        } else {
            hasCamera = !hasCamera;
            if (getenv("TORTURE_TRACE")) std::printf("  step %d: camera %s\n", step, hasCamera ? "given" : "taken");
            if (hasCamera) expect(engAddComponent(w, camera, cC, nullptr, 0), ENG_OK, "camera given");
            else expect(engRemoveComponent(w, camera, cC), ENG_OK, "camera taken");
        }
        if (cubes.size() > 400) {
            for (size_t i = 0; i < 100; ++i) if (engIsEntityAlive(w, cubes[i])) engDestroyEntity(w, cubes[i]);
            cubes.erase(cubes.begin(), cubes.begin() + 100);
        }
    }

    // ── the screen's UI and its images ──
    void uiOp() {
        const uint32_t r = rnd(100);
        if (r < 40) {
            EngUiFrame f = ENG_INIT(EngUiFrame);
            expect(engUiBeginFrame(w, &f), ENG_OK, "engUiBeginFrame");
            expect(engUiEndFrame(w), ENG_OK, "engUiEndFrame");
        } else if (r < 70) {
            const uint32_t iw = 1 + rnd(chance(10) ? 512 : 16), ih = 1 + rnd(16);
            std::vector<uint8_t> px(size_t(iw) * ih * 4, uint8_t(rnd(256)));
            EngUiImageDesc id = ENG_INIT(EngUiImageDesc);
            id.width = iw;
            id.height = ih;
            id.pixels = px.data();
            EngUiImage im = 0;
            const EngResult res = engUiCreateImage(w, &id, &im);
            if (images.size() >= 64) {
                expect(res, ENG_ERROR_REFUSED, "engUiCreateImage (past 64)");
            } else {
                expect(res, ENG_OK, "engUiCreateImage");
                if (res == ENG_OK) images.push_back(im);
            }
        } else if (r < 73) {   // to the limit, then one past it
            const uint8_t px[4] = {9, 9, 9, 255};
            EngUiImageDesc id = ENG_INIT(EngUiImageDesc);
            id.width = id.height = 1;
            id.pixels = px;
            while (images.size() < 64) {
                EngUiImage im = 0;
                const EngResult res = engUiCreateImage(w, &id, &im);
                expect(res, ENG_OK, "engUiCreateImage (to 64)");
                if (res != ENG_OK) return;
                images.push_back(im);
            }
            EngUiImage im = 0;
            expect(engUiCreateImage(w, &id, &im), ENG_ERROR_REFUSED, "engUiCreateImage (past 64)");
            if (im) fail("an image past the limit gave a handle");
        } else if (r < 80) {   // refused: no pixels, no size, short rows
            uint8_t px[16] = {};
            EngUiImageDesc id = ENG_INIT(EngUiImageDesc);
            const uint32_t k = rnd(3);
            id.width = k == 1 ? 0 : 2;
            id.height = 2;
            id.pixels = k == 0 ? nullptr : px;
            id.row_bytes = k == 2 ? 4 : 0;
            EngUiImage im = 0;
            expect(engUiCreateImage(w, &id, &im), ENG_ERROR_INVALID_ARGUMENT, "engUiCreateImage (bad)");
            if (im) fail("a refused image gave a handle");
        } else if (!images.empty()) {
            const size_t i = rnd(uint32_t(images.size()));
            expect(engUiDestroyImage(w, images[i]), ENG_OK, "engUiDestroyImage");
            expect(engUiDestroyImage(w, images[i]), ENG_ERROR_NOT_FOUND, "engUiDestroyImage (again)");
            images.erase(images.begin() + long(i));
        }
    }

    // ── panels ──
    bool readSurface(uint32_t surface, std::vector<uint8_t>& px, EngResult& res) {
        RendererDriver* d = rt->rendererDriver();
        auto* cap = d ? static_cast<const EngRendererCapture*>(d->part(ENG_RENDERER_CAPTURE, 1)) : nullptr;
        if (!cap) { res = ENG_ERROR_UNSUPPORTED; return false; }
        uint64_t size = px.size();
        res = cap->read_pixels(d->self(), surface, px.data(), &size);
        if (res == ENG_ERROR_BUFFER_TOO_SMALL) {
            px.resize(size_t(size));
            res = cap->read_pixels(d->self(), surface, px.data(), &size);
        }
        return res == ENG_OK;
    }

    void panelOp() {
        const uint32_t r = rnd(100);
        if (r < 30) {
            EngUiPanelDesc pd = ENG_INIT(EngUiPanelDesc);
            const bool bad = chance(15);
            pd.width = bad && chance(50) ? rf(-5, 0.9f) : rf(1, 300);
            pd.height = rf(1, 200);
            pd.scale = chance(30) ? 0 : rf(0.5f, 4);
            const float px = pd.width * (pd.scale > 0 ? pd.scale : 2);
            if (bad && pd.width >= 1) pd.scale = 4097.0f / pd.width + 1;   // past 4096 pixels
            const bool outOfRange = pd.width < 1 || pd.width * (pd.scale > 0 ? pd.scale : 2) > 4096.0f ||
                                    pd.height * (pd.scale > 0 ? pd.scale : 2) > 4096.0f;
            (void)px;
            EngEntity plane = 0;
            engCreateEntity(w, nullptr, &plane);
            const EngTransform t{{rf(-2, 2), rf(-1, 1), -1}, {0.7071f, 0, 0, 0.7071f}, {1, 1, 0.6f}};
            engAddComponent(w, plane, cT, &t, sizeof t);
            pd.entity = plane;
            EngUiPanel id = 0;
            uint32_t material = 0;
            const EngResult res = engUiCreatePanel(w, &pd, &id, &material);
            if (outOfRange) {   // full as well: either answer (the header orders neither)
                if (!(panels.size() >= 4 && res == ENG_ERROR_REFUSED))
                    expect(res, ENG_ERROR_INVALID_ARGUMENT, "engUiCreatePanel (out of range)");
                engDestroyEntity(w, plane);
            } else if (panels.size() >= 4) {
                expect(res, ENG_ERROR_REFUSED, "engUiCreatePanel (past 4)");
                engDestroyEntity(w, plane);
            } else {
                expect(res, ENG_OK, "engUiCreatePanel");
                if (res != ENG_OK) { engDestroyEntity(w, plane); return; }
                const EngMeshRenderer mr{planeMesh, material};
                engAddComponent(w, plane, cM, &mr, sizeof mr);
                panels.push_back({id, material, plane, pd.width, pd.height, pd.scale, false});
            }
        } else if (r < 60) {   // a frame, then its surface read back as libgui's background
            if (panels.empty()) return;
            Panel& p = panels[rnd(uint32_t(panels.size()))];
            const bool again = p.built;
            const uint64_t uploadsBefore = atlases().uploads;
            EngUiFrame pf = ENG_INIT(EngUiFrame);
            expect(engUiBeginPanelFrame(w, p.id, &pf), ENG_OK, "engUiBeginPanelFrame");
            expect(engUiEndPanelFrame(w, p.id), ENG_OK, "engUiEndPanelFrame");
            LibguiColor bg{};   // libgui's background, known once the frame is built
            if (pf.ui) libgui_frame_clear_color(static_cast<LibguiUi*>(pf.ui), &bg);
            p.built = true;
            const uint32_t surface = rt->gameUi() ? rt->gameUi()->panelSurface(p.id) : 0;
            if (!surface) { fail("a panel with no surface"); return; }
            std::vector<uint8_t> px(16);
            EngResult res = ENG_OK;
            bool got = false;
            for (int i = 0; i < 6 && !got; ++i) { stepOnce(); got = readSurface(surface, px, res); }
            ++g_counts["panel surfaces read"];
            if (!got) { fail("a panel's surface not read back: " + std::to_string(res)); return; }
            if (again) {   // its glyphs unchanged: its atlas was kept between its frames
                ++g_counts["panels built again, atlas kept"];
                if (const uint64_t more = atlases().uploads - uploadsBefore)
                    fail("a panel built again uploaded " + std::to_string(more) + " atlas pages");
            }
            const float s = p.scale > 0 ? p.scale : 2;
            const size_t want = size_t(std::lround(p.w * s)) * size_t(std::lround(p.h * s)) * 4;
            if (px.size() + 4 * 4096 < want || px.size() > want + 4 * 4096 * 2)
                fail("a panel's surface of " + std::to_string(px.size()) + " bytes, about " + std::to_string(want) + " wanted");
            auto near = [](uint8_t v, float c) { return std::abs(int(v) - int(std::lround(c * 255.0f))) <= 2; };
            if (!near(px[0], bg.r) || !near(px[1], bg.g) || !near(px[2], bg.b) || px[3] != 255) {
                char b[160];
                std::snprintf(b, sizeof b, "a panel's corner %u %u %u %u, not libgui's background (%.3f %.3f %.3f; ui %p)", px[0], px[1], px[2], px[3], bg.r, bg.g, bg.b, pf.ui);
                fail(b);
            }
        } else if (r < 85) {   // destroyed: its material off the plane first, then its surface is gone
            if (panels.empty()) return;
            const size_t i = rnd(uint32_t(panels.size()));
            const Panel p = panels[i];
            const uint32_t surface = rt->gameUi() ? rt->gameUi()->panelSurface(p.id) : 0;
            if (chance(70)) engRemoveComponent(w, p.plane, cM);   // else it draws as a missing one
            expect(engUiDestroyPanel(w, p.id), ENG_OK, "engUiDestroyPanel");
            expect(engUiDestroyPanel(w, p.id), ENG_ERROR_NOT_FOUND, "engUiDestroyPanel (again)");
            EngUiFrame pf = ENG_INIT(EngUiFrame);
            expect(engUiBeginPanelFrame(w, p.id, &pf), ENG_ERROR_NOT_FOUND, "engUiBeginPanelFrame (destroyed)");
            std::vector<uint8_t> px(16);
            EngResult res = ENG_OK;
            readSurface(surface, px, res);
            expect(res, ENG_ERROR_STALE_HANDLE, "read a destroyed panel's surface");
            if (chance(50)) engDestroyEntity(w, p.plane);
            panels.erase(panels.begin() + long(i));
        } else {   // its plane destroyed under it: the panel stays, drawn nowhere
            if (panels.empty()) return;
            Panel& p = panels[rnd(uint32_t(panels.size()))];
            if (engIsEntityAlive(w, p.plane) && chance(30)) engDestroyEntity(w, p.plane);
        }
    }

    // ── the window ──
    void windowOp() {
        const uint32_t r = rnd(100);
        if (r < 60) {
            const uint32_t ww = chance(10) ? 1 + rnd(40) : 160 + rnd(900), hh = chance(10) ? 1 + rnd(40) : 120 + rnd(600);
            expect(engSetWindowSize(e, win, ww, hh), ENG_OK, "engSetWindowSize");
            if (getenv("TORTURE_TRACE")) std::printf("  step %d: window %ux%u\n", step, ww, hh);
        } else if (r < 80) {
            expect(engSetWindowPosition(e, win, int32_t(rnd(400)), int32_t(40 + rnd(300))), ENG_OK, "engSetWindowPosition");
        } else {
            static const char* const kTitles[] = {"torture", "拷問", "🙂 frames", "", "a much longer title for a window than anyone would use"};
            expect(engSetWindowTitle(e, win, kTitles[rnd(5)]), ENG_OK, "engSetWindowTitle");
        }
    }

    void run(int steps) {
        // One cube's triangles, as the renderer counts them (its passes and
        // shadows included), learned once.
        EngRendererFrameStats a{}, b{};
        settle();
        stats(a);
        const EngEntity one = makeCube(0, 0, 0, 0.1f);
        settle();
        stats(b);
        engDestroyEntity(w, one);
        perCube = b.triangles - a.triangles;
        std::printf("  one cube: %llu triangles in a frame\n", (unsigned long long)perCube);
        if (perCube < 12) { fail("one cube drew fewer than 12 triangles"); return; }
        while (step < steps && g_failures < 30) {
            const uint32_t r = rnd(1000);
            if (r < 330) worldOp();
            else if (r < 470) uiOp();
            else if (r < 590) panelOp();
            else if (r < 640) windowOp();
            else if (r < 690) checkCopy(1 + rnd(chance(20) ? 200 : 12));
            else if (r < 693) {   // the world again: panels and images with it
                ++g_counts["worlds remade"];
                std::printf("  step %d: the world made again\n", step);
                endWorld();
                if (!w) return;
            } else if (r < 694) {   // the engine again, window and all
                ++g_counts["engines remade"];
                std::printf("  step %d: the engine made again\n", step);
                endWorld(false);
                engDestroyEngine(e);
                e = nullptr;
                if (beginEngine() != 0) { fail("the engine made again"); return; }
            }
            stepOnce();
        }
        checkCopy(5);
    }
};

}  // namespace

int main(int argc, char** argv) {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    const bool quick = argc > 1 && std::strcmp(argv[1], "quick") == 0;
    const int steps = quick ? 1200 : argc > 1 ? std::atoi(argv[1]) : 20000;
    const uint32_t seed = argc > 2 ? uint32_t(std::strtoul(argv[2], nullptr, 0)) : 0xC0FFEEu;
    std::printf("eng_renderer_contract_window_torture_test: %d steps, seed 0x%x\n", steps, seed);
    Torture t(seed);
    const int began = t.beginEngine();
    if (began == 77) { if (t.e) engDestroyEngine(t.e); return 77; }
    if (began == 0) t.run(steps);
    if (t.coveredSteps * 10 > t.frames) {
        std::printf("  FAIL  the window was covered for %llu frames of %llu (more than a tenth)\n",
                    (unsigned long long)t.coveredSteps, (unsigned long long)t.frames);
        ++g_failures;
    }
    if (t.w) t.endWorld(false);
    if (t.e) engDestroyEngine(t.e);
    std::printf("eng_renderer_contract_window_torture_test: %d steps; %llu frames, %llu with the window covered; calls made:\n",
                t.step, (unsigned long long)t.frames, (unsigned long long)t.coveredSteps);
    for (auto& [what, n] : g_counts) std::printf("    %8llu  %s\n", (unsigned long long)n, what.c_str());
    if (g_failures) {
        std::printf("eng_renderer_contract_window_torture_test: %d FAILURE(S)\n", g_failures);
        return 1;
    }
    std::printf("eng_renderer_contract_window_torture_test: all passed\n");
    return 0;
}
