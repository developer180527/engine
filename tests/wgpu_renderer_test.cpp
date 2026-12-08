// wgpu_renderer_test — the wgpu renderer (forward-wgpu, WO-146) draws: a wgpu
// device with no window renders into its own target, cleared to the
// camera's colour with one triangle on it, read back through the contract's
// `capture` shape (readPixels) as the bgfx renderer's goldens are.
//
// No GPU adapter (a CI virtual machine with no GPU): it says so by name
// and exits 77, which ctest reports as skipped, never as passed.
#include <cstdio>
#include <cstdlib>
#include <vector>

#include <flecs.h>

#include "animation/skeleton_registry.h"
#include "render/asset_registry.h"
#include "render/material_registry.h"
#include "render/wgpu/wgpu_renderer.h"
#include "render/texture_registry.h"

#include <wgpu.h>

namespace {

constexpr int kSize = 64;
constexpr int kSkip = 77;
int g_failures = 0;

void check(bool ok, const char* what) {
    std::printf("  %s  %s\n", ok ? "ok  " : "FAIL", what);
    if (!ok) ++g_failures;
}

// Draws frames until the capture asked for is back, at most 16.
bool capture(WgpuRenderer& r, std::vector<unsigned char>& out) {
    uint64_t size = out.size();
    for (int i = 0; i < 16; ++i) {
        const EngResult res = r.readPixels(DisplayView::Scene, out.data(), &size);
        if (res == ENG_OK) return true;
        if (res != ENG_NOT_READY) { std::printf("  FAIL  readPixels returned %d\n", int(res)); ++g_failures; return false; }
        r.frame();
    }
    std::printf("  FAIL  readPixels still not ready after 16 frames\n");
    ++g_failures;
    return false;
}

const unsigned char* at(const std::vector<unsigned char>& px, int x, int y) {
    return px.data() + (size_t(y) * kSize + size_t(x)) * 4;
}

bool near(const unsigned char* p, int r, int g, int b) {
    return std::abs(p[0] - r) <= 1 && std::abs(p[1] - g) <= 1 && std::abs(p[2] - b) <= 1 && p[3] == 255;
}

}  // namespace

int main() {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    std::printf("wgpu_renderer_test\n");
    // The pin, moved on purpose: third_party/wgpu-native at v29.0.1.1, which
    // the build hands wgpu as its version. A moved submodule fails here until
    // this line and WO-146's log move with it.
    check(wgpuGetVersion() == 0x1D000101u, "wgpu-native is the pinned v29.0.1.1");
    flecs::world world;
    AssetRegistry assets;
    TextureRegistry textures;
    MaterialRegistry materials;
    SkeletonRegistry skeletons;
    WgpuRenderer r;
    if (!r.init(nullptr, kSize, kSize, world, assets, textures, materials, skeletons)) {
        std::printf("  skip  no wgpu device here: %s\n", r.initError().c_str());
        return kSkip;
    }
    check(r.sceneW() == kSize && r.sceneH() == kSize, "the offscreen target is the size asked for");
    check(!r.homogeneousDepth(), "depth is [0, 1]");

    // The capture contract, before any frame.
    {
        uint64_t size = 0;
        check(r.readPixels(DisplayView::Scene, nullptr, &size) == ENG_ERROR_BUFFER_TOO_SMALL &&
                  size == uint64_t(kSize) * kSize * 4,
              "a short buffer is ENG_ERROR_BUFFER_TOO_SMALL with the size needed");
        std::vector<unsigned char> buf(size);
        check(r.readPixels(DisplayView::Scene, buf.data(), &size) == ENG_NOT_READY,
              "nothing drawn yet: ENG_NOT_READY");
        check(r.readPixels(DisplayView::Backbuffer, buf.data(), &size) == ENG_ERROR_UNSUPPORTED,
              "no window: the backbuffer is ENG_ERROR_UNSUPPORTED");
        check(r.readPixels(DisplayView::Scene, buf.data(), nullptr) == ENG_ERROR_INVALID_ARGUMENT,
              "no size: ENG_ERROR_INVALID_ARGUMENT");
    }

    // The camera's clear colour, then the triangle over it.
    const float identity[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
    const float clearA[4] = {0.25f, 0.5f, 0.75f, 1.0f};
    r.renderToBackbuffer(identity, identity, clearA, nullptr);
    std::vector<unsigned char> px(size_t(kSize) * kSize * 4);
    if (capture(r, px)) {
        bool corners = true;
        for (int c = 0; c < 4; ++c)
            corners = corners && near(at(px, (c & 1) ? kSize - 1 : 0, (c & 2) ? kSize - 1 : 0), 64, 128, 191);
        check(corners, "the four corners are the clear colour (64, 128, 191)");
        const unsigned char* mid = at(px, kSize / 2, kSize / 2);
        std::printf("        centre: %d %d %d %d\n", mid[0], mid[1], mid[2], mid[3]);
        check(!near(mid, 64, 128, 191) && mid[3] == 255, "the centre is the triangle, not the clear colour");
        // Its top vertex is red, its lower ones green and blue: above the
        // centre red leads, below it red does not.
        const unsigned char* top = at(px, kSize / 2, kSize / 2 - kSize / 4);
        const unsigned char* low = at(px, kSize / 2, kSize / 2 + kSize / 4);
        check(top[0] > top[1] && top[0] > top[2] && low[0] < low[1] + low[2],
              "rows top first: the red vertex is at the top");
    }

    // The next capture is the next frame, not the one before.
    const float clearB[4] = {1.0f, 0.0f, 0.0f, 1.0f};
    r.renderToBackbuffer(identity, identity, clearB, nullptr);
    if (capture(r, px))
        check(near(at(px, 0, 0), 255, 0, 0), "a new clear colour is in the next capture");

    // Draws handed to it are counted and the count resets with the frame.
    r.submitDraw({}, {}, identity);
    check(r.submittedDrawCount() == 1, "a submitted draw is counted");
    r.frame();
    check(r.submittedDrawCount() == 0, "the frame resets the count");

    r.shutdown();
    check(r.gpuErrors() == 0, "wgpu reported no validation error, shutdown included");
    std::printf("%s\n", g_failures ? "wgpu_renderer_test: FAILED" : "wgpu_renderer_test: passed");
    return g_failures ? 1 : 0;
}
