// librhi_renderer_test — the librhi renderer (forward-librhi, WO-090) draws: a
// librhi device with no window renders into its own target, cleared to the
// camera's colour with one triangle on it, read back through the contract's
// `capture` shape (readPixels) as the other renderers' are. Where the wgpu
// renderer is built too, both draw the same triangle (shaders/triangle.slang)
// and the two pictures are compared. A shader cooked for another renderer is
// refused by name; where the cook stack is built, shaders cooked for librhi
// by the shader cooker (metallibs) draw in place of the built-in triangle.
//
// No GPU (a CI virtual machine, or a Mac without the Metal compiler, where
// librhi builds only its Null backend and forward-librhi is not built): it
// says so by name and exits 77, which ctest reports as skipped, never passed.
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include <flecs.h>

#include "animation/skeleton_registry.h"
#include "render/asset_registry.h"
#include "render/librhi/librhi_renderer.h"
#include "render/material_registry.h"
#include "render/texture_registry.h"
#if LIBRHI_TEST_WITH_WGPU
#include "render/wgpu/wgpu_renderer.h"
#endif
#include <assetlib/shader_asset.h>
#if LIBRHI_TEST_COOKS
#include "assets/cookers/shader/shader_cooker.h"
#endif

namespace {

constexpr int kSize = 64;
constexpr int kSkip = 77;
int g_failures = 0;

void check(bool ok, const char* what) {
    std::printf("  %s  %s\n", ok ? "ok  " : "FAIL", what);
    if (!ok) ++g_failures;
}

// Draws frames until the capture asked for is back, at most 16.
bool capture(IRenderer& r, std::vector<unsigned char>& out) {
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

const float kIdentity[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};

}  // namespace

int main() {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    std::printf("librhi_renderer_test\n");
    flecs::world world;
    AssetRegistry assets;
    TextureRegistry textures;
    MaterialRegistry materials;
    SkeletonRegistry skeletons;
    LibrhiRenderer r;
    if (!r.init(nullptr, kSize, kSize, world, assets, textures, materials, skeletons)) {
        std::printf("  skip  no librhi GPU device here: %s\n", r.initError().c_str());
        return kSkip;
    }
    std::printf("        backend: %s\n", r.backendName());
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
    const float clearA[4] = {0.25f, 0.5f, 0.75f, 1.0f};
    r.renderToBackbuffer(kIdentity, kIdentity, clearA, nullptr);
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
        // Its lower-left vertex is green, its lower-right blue: the picture
        // is not mirrored.
        const unsigned char* left = at(px, kSize / 2 - kSize / 4, kSize / 2 + kSize / 6);
        const unsigned char* right = at(px, kSize / 2 + kSize / 4, kSize / 2 + kSize / 6);
        check(left[1] > left[2] && right[2] > right[1], "columns left first: green left, blue right");
    }

#if LIBRHI_TEST_WITH_WGPU
    // The same shader source on the second renderer: the same picture.
    {
        WgpuRenderer w;
        if (w.init(nullptr, kSize, kSize, world, assets, textures, materials, skeletons)) {
            w.useTriangle();
            w.renderToBackbuffer(kIdentity, kIdentity, clearA, nullptr);
            std::vector<unsigned char> wpx(px.size());
            if (capture(w, wpx)) {
                int worst = 0, off = 0;
                for (size_t i = 0; i < px.size(); ++i) {
                    const int d = std::abs(int(px[i]) - int(wpx[i]));
                    worst = d > worst ? d : worst;
                    off += d > 2;
                }
                std::printf("        against wgpu: worst channel difference %d, %d channels past 2/255\n",
                            worst, off);
                check(off == 0, "the triangle matches wgpu's within 2/255 in every channel");
            }
            w.shutdown();
        } else {
            std::printf("  note  no wgpu device, so no comparison: %s\n", w.initError().c_str());
        }
    }
#endif

    // Another renderer's shader is refused by name, before librhi sees it (G3).
    for (const char* other : {"bgfx", "wgpu"}) {
        assetlib::ShaderAsset sh;
        sh.name = "standard";
        sh.renderer = other;
        sh.vsEntry = "vsMain";
        sh.fsEntry = "fsMain";
        sh.blob = {1, 2, 3, 4};
        sh.variants.push_back({0, assetlib::kProfileMetallib, 0, 2, 2, 2});
        std::string why;
        char what[96];
        std::snprintf(what, sizeof what, "a shader cooked for %s is refused, naming it and %s", other, other);
        check(!r.useShader(sh, &why) && why.find(other) != std::string::npos
                  && why.find("standard") != std::string::npos, what);
        std::printf("        %s\n", why.c_str());
    }
    // Bytes librhi cannot make a pipeline of: refused, counted, and the
    // triangle drawn before still draws. On a renderer of its own, so the
    // first one's error count stays its own.
    {
        LibrhiRenderer r2;
        if (r2.init(nullptr, kSize, kSize, world, assets, textures, materials, skeletons)) {
            assetlib::ShaderAsset bad;
            bad.name = "bad";
            bad.renderer = "librhi";
            bad.vsEntry = "vsMain";
            bad.fsEntry = "fsMain";
            bad.blob.assign(64, 0x5a);
            bad.variants.push_back({0, assetlib::kProfileMetallib, 0, 32, 32, 32});
            std::string why;
            check(!r2.useShader(bad, &why) && r2.gpuErrors() > 0,
                  "bytes that are no metallib are refused and counted, not kept as the program");
            std::printf("        %s\n", why.c_str());
            r2.renderToBackbuffer(kIdentity, kIdentity, clearA, nullptr);
            std::vector<unsigned char> px2(px.size());
            if (capture(r2, px2)) {
                const unsigned char* top = at(px2, kSize / 2, kSize / 2 - kSize / 4);
                check(top[0] > top[1] && top[0] > top[2], "and the triangle drawn before still draws");
            }
            r2.shutdown();
        }
    }

#if LIBRHI_TEST_COOKS
    {
        namespace fs = std::filesystem;
        std::error_code ec;
        const fs::path dir = fs::temp_directory_path() / "engine_librhi_renderer_test";
        fs::remove_all(dir, ec);
        fs::create_directories(dir, ec);
        ShaderCooker cooker;
        auto cook = [&](const std::string& name, const std::string& manifest, assetlib::ShaderAsset& out) {
            std::ofstream(dir / (name + ".shader")) << manifest;
            assetlib::CookContext ctx;
            ctx.sourcePath = dir / (name + ".shader");
            ctx.outputPath = dir / (name + ".cshader");
            const assetlib::CookResult res = cooker.cook(ctx);
            if (!res.success) std::printf("        cook %s: %s\n", name.c_str(), res.error.c_str());
            return res.success && assetlib::loadShader(out, ctx.outputPath);
        };
        std::vector<unsigned char> builtin = px;   // the built-in triangle, from above
        {
            const float c[4] = {0.25f, 0.5f, 0.75f, 1.0f};
            r.renderToBackbuffer(kIdentity, kIdentity, c, nullptr);
            capture(r, builtin);
        }
        // The engine's triangle.slang through the cooker: the same picture as
        // the one compiled as the engine builds.
        assetlib::ShaderAsset tri;
        const bool cooked = cook("triangle", std::string(R"({ "renderer": "librhi", "name": "triangle", "slang": ")")
                                                 + ENGINE_SOURCE_DIR + R"(/shaders/triangle.slang" })", tri);
        std::string why;
        check(cooked && tri.renderer == "librhi" && r.useShader(tri, &why),
              "shaders/triangle.slang cooked for librhi is taken");
        if (!why.empty()) std::printf("        %s\n", why.c_str());
        if (cooked && capture(r, px)) {
            int off = 0;
            for (size_t i = 0; i < px.size(); ++i) off += std::abs(int(px[i]) - int(builtin[i])) > 0;
            check(off == 0, "the cooked triangle draws exactly as the built-in one");
        }
        // A full-screen triangle in one colour: every pixel is the shader's.
        std::ofstream(dir / "fill.slang")
            << "[shader(\"vertex\")] float4 vsMain(uint i : SV_VertexID) : SV_Position {\n"
               "    float2 p[3] = { float2(-1.0, -1.0), float2(3.0, -1.0), float2(-1.0, 3.0) };\n"
               "    return float4(p[i], 0.0, 1.0);\n}\n"
               "[shader(\"fragment\")] float4 fsMain() : SV_Target { return float4(0.0, 1.0, 0.0, 1.0); }\n";
        assetlib::ShaderAsset fill;
        const bool filled = cook("fill", R"({ "renderer": "librhi", "name": "fill", "slang": "fill.slang" })", fill)
                            && r.useShader(fill, &why);
        check(filled, "a second cooked shader is taken");
        if (filled && capture(r, px))
            check(near(at(px, 0, 0), 0, 255, 0) && near(at(px, kSize - 1, kSize - 1), 0, 255, 0),
                  "it is what draws: every corner is its green");
        if (cooked) r.useShader(tri);   // the triangle again, for what follows
        fs::remove_all(dir, ec);
    }
#endif

    // The next capture is the next frame, not the one before.
    const float clearB[4] = {1.0f, 0.0f, 0.0f, 1.0f};
    r.renderToBackbuffer(kIdentity, kIdentity, clearB, nullptr);
    if (capture(r, px))
        check(near(at(px, 0, 0), 255, 0, 0), "a new clear colour is in the next capture");

    // Draws handed to it are counted and the count resets with the frame.
    r.submitDraw({}, {}, kIdentity);
    check(r.submittedDrawCount() == 1, "a submitted draw is counted");
    r.frame();
    check(r.submittedDrawCount() == 0, "the frame resets the count");

    // Many frames offscreen: two in flight, never a third (the wait), and no
    // validation error from reusing the target.
    for (int i = 0; i < 60; ++i) r.frame();
    check(r.gpuErrors() == 0, "sixty more frames: no validation error");

    r.shutdown();
    check(r.gpuErrors() == 0, "librhi reported no validation error, shutdown included");
    check(r.readPixels(DisplayView::Scene, px.data(), nullptr) == ENG_ERROR_INVALID_ARGUMENT,
          "after shutdown a call is answered, not a crash");
    std::printf("%s\n", g_failures ? "librhi_renderer_test: FAILED" : "librhi_renderer_test: passed");
    return g_failures ? 1 : 0;
}
