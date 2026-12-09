// wgpu_renderer_test — the wgpu renderer (forward-wgpu, WO-146) draws: a wgpu
// device with no window renders into its own target, cleared to the
// camera's colour with one triangle on it, read back through the contract's
// `capture` shape (readPixels) as the bgfx renderer's goldens are.
//
// Its shaders are Slang (shaders/triangle.slang, compiled as the engine
// builds). Where the cook stack is built it also draws with shaders cooked by
// the shader cooker: the same triangle, then a full-screen one whose colour
// proves the cooked shader drew; and it refuses a shader cooked for bgfx.
// Then meshes (WO-146): a mesh cooked by the mesh cooker, drawn from its
// cooked file in the layout its flags describe; a mesh of another layout;
// and the refusals when shader and mesh disagree on an attribute.
//
// No GPU adapter (a CI virtual machine with no GPU): it says so by name
// and exits 77, which ctest reports as skipped, never as passed.
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include <assetlib/shader_asset.h>
#include <assetlib/texture_asset.h>

#include <flecs.h>

#include "animation/skeleton_registry.h"
#include "animation/skin_palette.h"
#include "components/skinned_mesh.h"
#include "render/asset_registry.h"
#include "render/material.h"
#include "render/material_registry.h"
#include "render/gpu.h"
#include "render/gpu_backend.h"
#include "render/primitive_library.h"
#include "render/vertex.h"
#include "render/view_math.h"
#include <cmath>
#include "render/wgpu/wgpu_forward.h"
#include "components/light.h"
#include "components/mesh_renderer.h"
#include "core/colour.h"
#include "core/cube_lut.h"
#include "core/debug_draw.h"
#include "core/output_transform.h"
#include "core/transform.h"
#include "render/texture.h"
#include "render/wgpu/wgpu_gpu.h"
#include "render/wgpu/wgpu_renderer.h"
#include "render/texture_registry.h"

#include <wgpu.h>
#if ENGINE_WITH_GAME_UI
#include <iterator>
#include <libgui.h>
#endif

#if WGPU_TEST_COOKS
#include "assets/asset_storage.h"
#include "assets/cookers/mesh/mesh_cooker.h"
#include "assets/loaders/mesh_loader.h"
#include "assets/cookers/shader/shader_cooker.h"
#endif
#include <assetlib/mesh_asset.h>
#include <cstring>

namespace {

constexpr int kSize = 64;
constexpr int kSkip = 77;
int g_failures = 0;

// `what` is a printf format; its arguments follow.
template <class... A>
void check(bool ok, const char* what, A... args) {
    std::printf("  %s  ", ok ? "ok  " : "FAIL");
    if constexpr (sizeof...(A) == 0) std::fputs(what, stdout);
    else std::printf(what, args...);
    std::printf("\n");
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
    check(gpu::installedBackend() && std::string(gpu::installedBackend()) == "wgpu",
          "the upload seam is wgpu's while it is up (WO-146)");
    check(!r.homogeneousDepth(), "depth is [0, 1]");
    // The program checks first: one program alone, no scene (the scene's are
    // at the end, after useScene).
    r.useTriangle();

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

    // A draw of no mesh is dropped when submitted, as bgfx's renderer drops
    // it (SceneExtractor::submit); a real one is counted with the scene, below.
    r.submitDraw({}, {}, identity);
    check(r.submittedDrawCount() == 0, "a draw of no mesh is not taken");

    // A shader cooked for bgfx is refused by name, before wgpu sees it (G3).
    {
        assetlib::ShaderAsset bgfxShader;
        bgfxShader.name = "standard";
        bgfxShader.renderer = "bgfx";
        bgfxShader.blob = {1, 2, 3, 4};
        bgfxShader.variants.push_back({0, assetlib::kProfileMetal, 0, 2, 2, 2});
        std::string why;
        check(!r.useShader(bgfxShader, &why) && why.find("bgfx") != std::string::npos
                  && why.find("standard") != std::string::npos,
              "a shader cooked for bgfx is refused, naming it and bgfx");
        std::printf("        %s\n", why.c_str());
    }

    // WGSL wgpu rejects is refused, and the program drawn before stays. On a
    // renderer of its own: the rejection is a wgpu error, which it counts.
    {
        WgpuRenderer r2;
        if (r2.init(nullptr, kSize, kSize, world, assets, textures, materials, skeletons)) {
            r2.useTriangle();
            assetlib::ShaderAsset bad;
            bad.name = "bad";
            bad.renderer = "wgpu";
            bad.vsEntry = "vsMain";
            bad.fsEntry = "fsMain";
            const std::string text = "@vertex fn vsMain() -> @builtin(position) vec4f { return nope; }";
            bad.blob.assign(text.begin(), text.end());
            bad.variants.push_back({0, assetlib::kProfileWgsl, 0, uint32_t(text.size()), 0,
                                    uint32_t(text.size())});
            std::string why;
            check(!r2.useShader(bad, &why) && r2.gpuErrors() > 0,
                  "WGSL wgpu rejects is refused, not kept as the program");
            r2.renderToBackbuffer(identity, identity, clearA, nullptr);
            std::vector<unsigned char> px2(px.size());
            if (capture(r2, px2)) {
                const unsigned char* top = at(px2, kSize / 2, kSize / 2 - kSize / 4);
                check(top[0] > top[1] && top[0] > top[2], "and the triangle it drew before still draws");
            }
            r2.shutdown();
        }
        check(gpu::installedBackend() && std::string(gpu::installedBackend()) == "wgpu",
              "a second wgpu renderer coming and going leaves the first one's seam open");
    }

#if WGPU_TEST_COOKS
    {
        namespace fs = std::filesystem;
        std::error_code ec;
        const fs::path dir = fs::temp_directory_path() / "engine_wgpu_renderer_test";
        fs::remove_all(dir, ec);
        fs::create_directories(dir, ec);
        ShaderCooker cooker;
        auto cook = [&](const std::string& name, const std::string& manifest,
                        assetlib::ShaderAsset& out) {
            std::ofstream(dir / (name + ".shader")) << manifest;
            assetlib::CookContext ctx;
            ctx.sourcePath = dir / (name + ".shader");
            ctx.outputPath = dir / (name + ".cshader");
            const assetlib::CookResult res = cooker.cook(ctx);
            if (!res.success) std::printf("        cook %s: %s\n", name.c_str(), res.error.c_str());
            return res.success && assetlib::loadShader(out, ctx.outputPath);
        };

        // The engine's own triangle.slang, through the cooker this time.
        assetlib::ShaderAsset tri;
        const bool cooked = cook("triangle", std::string(R"({ "renderer": "wgpu", "name": "triangle", "slang": ")")
                                                 + ENGINE_SOURCE_DIR + R"(/shaders/triangle.slang" })", tri);
        check(cooked && tri.renderer == "wgpu", "shaders/triangle.slang cooks for wgpu");
        std::string why;
        check(cooked && r.useShader(tri, &why), "the cooked triangle is taken");
        r.renderToBackbuffer(identity, identity, clearA, nullptr);
        if (cooked && capture(r, px)) {
            const unsigned char* top = at(px, kSize / 2, kSize / 2 - kSize / 4);
            check(near(at(px, 0, 0), 64, 128, 191) && top[0] > top[1] && top[0] > top[2],
                  "the cooked triangle draws as the built-in one did");
        }

        // A full-screen triangle in one colour: every pixel is the shader's.
        std::ofstream(dir / "fill.slang")
            << "[shader(\"vertex\")] float4 vsMain(uint i : SV_VertexID) : SV_Position {\n"
               "    float2 p[3] = { float2(-1.0, -1.0), float2(3.0, -1.0), float2(-1.0, 3.0) };\n"
               "    return float4(p[i], 0.0, 1.0);\n}\n"
               "[shader(\"fragment\")] float4 fsMain() : SV_Target { return float4(0.0, 1.0, 0.0, 1.0); }\n";
        assetlib::ShaderAsset fill;
        const bool filled = cook("fill", R"({ "renderer": "wgpu", "name": "fill", "slang": "fill.slang" })", fill)
                            && r.useShader(fill, &why);
        check(filled, "a second cooked shader is taken");
        r.renderToBackbuffer(identity, identity, clearA, nullptr);
        if (filled && capture(r, px))
            check(near(at(px, 0, 0), 0, 255, 0) && near(at(px, kSize - 1, kSize - 1), 0, 255, 0),
                  "it is what draws: every corner is its green");

        // Textures by name (WO-146). The shader reads baseColor only; the
        // manifest gives baseColor the flat-normal colour and normalMap white,
        // so the picture says which fallback went to which binding.
        std::ofstream(dir / "tex.slang")
            << "Texture2D normalMap;\nTexture2D baseColor;\nSamplerState linearSampler;\n"
               "struct VsOut { float4 position : SV_Position; float2 uv : TEXCOORD0; };\n"
               "[shader(\"vertex\")] VsOut vsMain(uint i : SV_VertexID) {\n"
               "    float2 p[3] = { float2(-1.0, -1.0), float2(3.0, -1.0), float2(-1.0, 3.0) };\n"
               "    VsOut o; o.position = float4(p[i], 0.0, 1.0); o.uv = p[i] * 0.5 + 0.5; return o;\n}\n"
               "[shader(\"fragment\")] float4 fsMain(VsOut v) : SV_Target {\n"
               "    return baseColor.Sample(linearSampler, v.uv);\n}\n";
        assetlib::ShaderAsset tex;
        const bool texCooked = cook("tex", R"({ "renderer": "wgpu", "name": "tex", "slang": "tex.slang",
            "samplers": [ { "name": "baseColor", "fallback": "flatNormal" },
                          { "name": "normalMap", "fallback": "white" } ] })", tex)
                               && r.useShader(tex, &why);
        check(texCooked, "a shader with two textures and a sampler is taken");
        r.renderToBackbuffer(identity, identity, clearA, nullptr);
        if (texCooked && capture(r, px))
            check(near(at(px, 0, 0), 128, 128, 255),
                  "with no material, baseColor binds its own fallback (flat normal), not normalMap's");

        // A material names its textures; the renderer finds each by name.
        Material mat;
        // baseColor first: a renderer taking the last-listed texture, or
        // matching by position, would draw the flat normal.
        mat.textureBinds.push_back({"", 0, {}, "white", "baseColor"});
        mat.textureBinds.push_back({"", 0, {}, "flatNormal", "normalMap"});
        check(texCooked && r.useMaterial(mat, &why), "a material naming both textures is taken");
        r.renderToBackbuffer(identity, identity, clearA, nullptr);
        if (texCooked && capture(r, px))
            check(near(at(px, kSize / 2, kSize / 2), 255, 255, 255),
                  "the material's baseColor (white) is what draws");

        Material loaded = mat;
        loaded.textureBinds[0].texture = TextureHandle{1};
        check(!r.useMaterial(loaded, &why) && why.find("baseColor") != std::string::npos,
              "a material naming a texture the registry does not have is refused");
        Material odd = mat;
        odd.textureBinds[0].fallback = "magenta";
        check(!r.useMaterial(odd, &why) && why.find("magenta") != std::string::npos,
              "an unknown fallback is refused by name");

        // ── Meshes: the cook defines the vertex format (WO-146) ─────────────
        // A triangle the mesh cooker cooks from an .obj, read back from its
        // cooked file, the one bgfx's loader reads. The shader draws it flat
        // and colours it with its normal, so the picture says the normal was
        // read from where the flags put it, not from the position or the uv.
        std::ofstream(dir / "tri.obj")
            << "v -0.9 -0.9 0\nv 0.9 -0.9 0\nv 0 0.9 0\n"
               "vt 0 0\nvt 1 0\nvt 0.5 1\nvn 0 0 1\n"
               "f 1/1/1 2/2/1 3/3/1\n";
        assetlib::CookContext mctx;
        mctx.sourcePath = dir / "tri.obj";
        mctx.outputPath = dir / "tri.cmesh";
        const assetlib::CookResult mres = MeshCooker{}.cook(mctx);
        if (!mres.success) std::printf("        cook tri.obj: %s\n", mres.error.c_str());
        assetlib::MeshAsset tri3;
        // Read twice: here for the normal it carries, and by the runtime's
        // own loader (MeshBinaryLoader), which uploads it through the seam,
        // where it lands on wgpu because wgpu's backend is installed.
        bool meshCooked = mres.success && assetlib::loadMesh(tri3, mctx.outputPath);
        AssetStorage storage{assets, textures, materials};
        const MeshHandle triHandle = meshCooked
            ? MeshBinaryLoader::load(mctx.outputPath, (dir / "tri.obj").string(), storage) : MeshHandle{};
        const Mesh* triMesh = assets.getMesh(triHandle);
        check(triMesh && triMesh->vbh.valid() && triMesh->ibh.valid(),
              "the runtime's mesh loader uploads it through the seam, into a wgpu buffer");
        meshCooked = meshCooked && triMesh;
        auto useTri = [&] { return r.useMesh(triMesh->vbh, triMesh->ibh, triMesh->indexCount, &why); };
        check(meshCooked && tri3.header.vertexFlags == (assetlib::VF_POSITION | assetlib::VF_NORMAL
                                                        | assetlib::VF_TANGENT | assetlib::VF_UV0),
              "the mesh cooker writes the format as flags: position, normal, tangent, uv0");
        std::ofstream(dir / "lit.slang")
            << "struct VsIn { float3 position : POSITION; float3 normal : NORMAL; };\n"
               "struct VsOut { float4 position : SV_Position; float3 normal : NORMAL; };\n"
               "[shader(\"vertex\")] VsOut vsMain(VsIn i) {\n"
               "    VsOut o; o.position = float4(i.position.xy, 0.5, 1.0); o.normal = i.normal; return o;\n}\n"
               "[shader(\"fragment\")] float4 fsMain(VsOut v) : SV_Target {\n"
               "    return float4(abs(v.normal), 1.0);\n}\n";
        assetlib::ShaderAsset lit;
        const bool litCooked = cook("lit", R"({ "renderer": "wgpu", "name": "lit", "slang": "lit.slang" })", lit);
        check(litCooked && lit.vertexInputs.size() == 2,
              "a shader's cook records the vertex attributes it reads");
        const bool drawsMesh = meshCooked && litCooked && r.useShader(lit, &why) && useTri();
        if (!drawsMesh) std::printf("        %s\n", why.c_str());
        check(drawsMesh, "the cooked mesh is taken");
        r.renderToBackbuffer(identity, identity, clearA, nullptr);
        if (drawsMesh && capture(r, px)) {
            float n[3];
            std::memcpy(n, tri3.vertexData.data()
                           + assetlib::vertexAttributeOffset(tri3.header.vertexFlags, assetlib::VF_NORMAL),
                        sizeof n);
            const unsigned char* c = at(px, kSize / 2, kSize / 2);
            std::printf("        centre: %d %d %d (normal %.2f %.2f %.2f)\n", c[0], c[1], c[2],
                        n[0], n[1], n[2]);
            check(near(c, int(std::abs(n[0]) * 255 + 0.5f), int(std::abs(n[1]) * 255 + 0.5f),
                       int(std::abs(n[2]) * 255 + 0.5f)),
                  "it draws, coloured by the normal its cooked file carries");
            check(near(at(px, 1, 1), 64, 128, 191), "and only the triangle: a corner is the clear colour");
        }

        // Another layout: position, normal, colour (no tangent, no uv). The
        // colour sits at byte 24, where the engine's own vertex has its
        // tangent: a renderer assuming that vertex would read floats as it.
        assetlib::MeshAsset pc;
        pc.header.vertexFlags = assetlib::VF_POSITION | assetlib::VF_NORMAL | assetlib::VF_COLOR;
        pc.header.vertexStride = assetlib::vertexStride(pc.header.vertexFlags);
        pc.header.vertexCount = 3;
        pc.header.indexCount = 3;
        pc.header.indexStride = 2;
        pc.header.submeshCount = 1;
        const float pcPos[3][2] = {{-1.0f, -1.0f}, {3.0f, -1.0f}, {-1.0f, 3.0f}};
        for (int v = 0; v < 3; ++v) {
            uint8_t vert[28] = {};
            const float p[3] = {pcPos[v][0], pcPos[v][1], 0.0f}, nn[3] = {0, 0, 1};
            std::memcpy(vert, p, 12);
            std::memcpy(vert + 12, nn, 12);
            const uint8_t rgba[4] = {255, 0, 255, 255};
            std::memcpy(vert + 24, rgba, 4);
            pc.vertexData.insert(pc.vertexData.end(), vert, vert + 28);
        }
        const uint16_t pcIdx[3] = {0, 1, 2};
        pc.indexData.assign(reinterpret_cast<const uint8_t*>(pcIdx),
                            reinterpret_cast<const uint8_t*>(pcIdx) + sizeof pcIdx);
        pc.submeshes.emplace_back().indexCount = 3;
        assetlib::MeshAsset pcRead;
        bool pcFile = assetlib::saveMesh(pc, dir / "pc.cmesh")
                      && assetlib::loadMesh(pcRead, dir / "pc.cmesh");
        check(pcFile && pcRead.header.vertexStride == 28, "a 28-byte position-normal-colour mesh round-trips");
        // The runtime's loaders draw the engine's two formats only, so this
        // one goes through the seam by hand, as they call it.
        gpu::VertexBufferHandle pcVb = gpu::createVertexBuffer(
            gpu::copy(pcRead.vertexData.data(), uint32_t(pcRead.vertexData.size())), pcRead.header.vertexFlags);
        gpu::IndexBufferHandle pcIb = gpu::createIndexBuffer(
            gpu::copy(pcRead.indexData.data(), uint32_t(pcRead.indexData.size())), gpu::IndexFormat::U16);
        pcFile = pcFile && pcVb.valid() && pcIb.valid();
        auto usePc = [&] { return r.useMesh(pcVb, pcIb, 3, &why); };
        std::ofstream(dir / "tint.slang")
            << "struct VsOut { float4 position : SV_Position; float4 colour : COLOR; };\n"
               "[shader(\"vertex\")] VsOut vsMain(float3 position : POSITION, float4 colour : COLOR) {\n"
               "    VsOut o; o.position = float4(position.xy, 0.5, 1.0); o.colour = colour; return o;\n}\n"
               "[shader(\"fragment\")] float4 fsMain(VsOut v) : SV_Target { return v.colour; }\n";
        assetlib::ShaderAsset tint;
        const bool tintCooked = cook("tint", R"({ "renderer": "wgpu", "name": "tint", "slang": "tint.slang" })", tint);
        // The lit shader reads no colour: this mesh is fine for it too, so
        // take the mesh first, then the shader (the other order of the two).
        const bool drawsPc = pcFile && tintCooked && usePc() && r.useShader(tint, &why);
        if (!drawsPc) std::printf("        %s\n", why.c_str());
        check(drawsPc, "a mesh of another layout, then a shader reading its colour, are taken");
        r.renderToBackbuffer(identity, identity, clearA, nullptr);
        if (drawsPc && capture(r, px))
            check(near(at(px, kSize / 2, kSize / 2), 255, 0, 255) && near(at(px, 0, 0), 255, 0, 255),
                  "the colour is read from where the flags put it (byte 24), as unorm8");

        // Disagreements, refused by the attribute's semantic.
        std::ofstream(dir / "tan.slang")
            << "[shader(\"vertex\")] float4 vsMain(float3 position : POSITION, float4 tangent : TANGENT)"
               " : SV_Position { return float4(position.xy + tangent.xy * 0.0, 0.5, 1.0); }\n"
               "[shader(\"fragment\")] float4 fsMain() : SV_Target { return 1.0; }\n";
        assetlib::ShaderAsset tan;
        const bool tanCooked = cook("tan", R"({ "renderer": "wgpu", "name": "tan", "slang": "tan.slang" })", tan);
        check(tanCooked && !r.useShader(tan, &why) && why.find("TANGENT") != std::string::npos,
              "a shader reading a tangent the current mesh lacks is refused by its semantic");
        check(meshCooked && !useTri() && why.find("COLOR") != std::string::npos,
              "a mesh without the colour the current shader reads is refused, naming COLOR");
        check(meshCooked && r.useShader(lit, &why) && useTri() && tanCooked
                  && r.useShader(tan, &why),
              "the tangent shader is taken once the mesh carries a tangent");
        check(pcFile && !usePc() && why.find("TANGENT") != std::string::npos,
              "and a mesh without one is then refused, by the same name");
        check(!r.useMesh(pcVb, pcIb, 4, &why) && why.find("indices") != std::string::npos,
              "a draw of more indices than the buffer holds is refused");
        gpu::destroy(pcVb);
        gpu::destroy(pcIb);
        check(!r.useMesh(pcVb, pcIb, 3, &why) && why.find("not wgpu's") != std::string::npos,
              "a destroyed mesh is refused");

        // ── Textures through the seam (WO-146) ──────────────────────────────
        // A loaded texture is the registry's, uploaded through gpu.h as the
        // runtime's loaders do; the material names it and wgpu binds it.
        const uint8_t orange[2 * 2 * 4] = {255, 128, 0, 255, 255, 128, 0, 255,
                                           255, 128, 0, 255, 255, 128, 0, 255};
        check(gpu::textureFormatSupported(assetlib::kTexRGBA8, gpu::ColourSpace::Linear),
              "RGBA8 can be uploaded");
        const gpu::TextureHandle th = gpu::createTexture2D(2, 2, 1, assetlib::kTexRGBA8,
            gpu::ColourSpace::Linear, gpu::copy(orange, sizeof orange));
        const TextureHandle orangeTex = textures.addTexture(Texture(th, 2, 2));
        check(th.valid(), "a texture uploads through the seam");
        Material withTex = mat;
        withTex.textureBinds[0].texture = orangeTex;   // baseColor
        const bool texBound = texCooked && r.useShader(tex, &why) && r.useMaterial(withTex, &why);
        if (!texBound) std::printf("        %s\n", why.c_str());
        check(texBound, "a material naming a loaded texture is taken");
        r.renderToBackbuffer(identity, identity, clearA, nullptr);
        if (texBound && capture(r, px))
            check(near(at(px, kSize / 2, kSize / 2), 255, 128, 0), "the loaded texture is what draws");

        // BC1, one 4x4 block of pure red (both endpoints 0xF800, every index
        // 0): a compressed format reaches wgpu where the device has BC.
        const uint8_t redBlock[8] = {0x00, 0xF8, 0x00, 0xF8, 0, 0, 0, 0};
        if (gpu::textureFormatSupported(assetlib::kTexBC1, gpu::ColourSpace::Linear)) {
            const gpu::TextureHandle bh = gpu::createTexture2D(4, 4, 1, assetlib::kTexBC1,
                gpu::ColourSpace::Linear, gpu::copy(redBlock, sizeof redBlock));
            Material withBc = withTex;
            withBc.textureBinds[0].texture = textures.addTexture(Texture(bh, 4, 4));
            const bool bcBound = bh.valid() && r.useMaterial(withBc, &why);
            check(bcBound, "a BC1 texture uploads and is taken");
            r.renderToBackbuffer(identity, identity, clearA, nullptr);
            if (bcBound && capture(r, px))
                check(near(at(px, kSize / 2, kSize / 2), 255, 0, 0), "it draws its red");
            textures.removeTexture(withBc.textureBinds[0].texture);
        } else {
            std::printf("  note  this device has no BC compression: BC1 not tried\n");
        }
        check(textures.removeTexture(orangeTex) && !r.useMaterial(withTex, &why)
                  && why.find("baseColor") != std::string::npos,
              "once the registry drops it, a material naming it is refused");
        check(r.useMaterial(mat, &why), "and the fallbacks still bind");
        fs::remove_all(dir, ec);
    }
#endif

    // A shader binding a resource it did not declare for materials (the
    // engine's own, like a shadow map) is refused by name: none is provided yet.
    {
        assetlib::ShaderAsset eng;
        eng.name = "shadowed";
        eng.renderer = "wgpu";
        eng.vsEntry = "vsMain";
        eng.fsEntry = "fsMain";
        eng.blob = {'x', 'x'};
        eng.variants.push_back({0, assetlib::kProfileWgsl, 0, 1, 1, 1});
        eng.bindings.push_back({"shadowMap", 0, 0, assetlib::kBindTexture2D});
        std::string why;
        check(!r.useShader(eng, &why) && why.find("shadowMap") != std::string::npos,
              "a texture the shader did not declare for materials is refused by name");
    }

    // ── The scene: the opaque and output passes (WO-146) ────────────────────
    // The world's entities, extracted as bgfx's renderer extracts them, culled
    // and sorted by the same code, drawn with per-draw data in a storage
    // buffer and the standard shader ported to Slang.
    {
        r.useScene();
        PrimitiveLibrary prims;
        prims.init(assets);   // through gpu.h: wgpu's buffers
        float view[16], proj[16];
        viewmath::lookAt(view, {0, 0, 5}, {0, 0, 0}, {0, 1, 0});
        viewmath::perspective(proj, 50.0f, 1.0f, 0.1f, 50.0f, r.homogeneousDepth());
        auto frameOf = [&](std::vector<unsigned char>& out) {
            r.renderToBackbuffer(view, proj, clearA, nullptr);
            return capture(r, out);
        };
        auto cubeAt = [&](float x, float y, float z, float scale, MaterialHandle m) {
            Transform t;
            t.position = {x, y, z};
            t.scale = {scale, scale, scale};
            return world.entity().set<Transform>(t).set<MeshRenderer>({prims.cube(), m});
        };
        // The clear colour is decoded to linear for the HDR target (as bgfx's
        // is) and goes through the output pass like everything else.
        const display::Rgb clearOut = display::outputPixel(
            {colour::srgbToLinear(clearA[0]), colour::srgbToLinear(clearA[1]), colour::srgbToLinear(clearA[2])},
            1.0f, display::ToneMapper::PbrNeutral);
        auto isClear = [&](const unsigned char* p) {
            return near(p, int(clearOut.r * 255.0f + 0.5f), int(clearOut.g * 255.0f + 0.5f),
                        int(clearOut.b * 255.0f + 0.5f));
        };
        const float white[4] = {1, 1, 1, 1}, red[4] = {1, 0, 0, 1}, green[4] = {0, 1, 0, 1};
        const MaterialHandle whiteMat = materials.addMaterial(Material::standard(white, 0.7f, 0.0f));
        const MaterialHandle redMat = materials.addMaterial(Material::standard(red, 0.7f, 0.0f));
        const MaterialHandle greenMat = materials.addMaterial(Material::standard(green, 0.7f, 0.0f));

        // An empty world: the clear colour, decoded to linear for the HDR
        // target and encoded back by the output pass.
        if (frameOf(px))
            check(isClear(at(px, 0, 0)) && isClear(at(px, kSize / 2, kSize / 2)),
                  "an empty world is the clear colour, through the HDR target and output pass as the CPU reference");
        check(r.forwardStats().drawCalls == 0, "and draws nothing");

        // Ambient only (a light of no intensity): the cube's face is the white
        // base colour times the ambient, exposed, tone mapped and encoded as
        // the CPU reference does it (core/output_transform.h).
        Light dark;
        dark.intensity = 0.0f;
        flecs::entity light = world.entity().set<Transform>(Transform{}).set<Light>(dark);
        flecs::entity c0 = cubeAt(0, 0, 0, 1, whiteMat);
        if (frameOf(px)) {
            const display::Rgb want = display::outputPixel({0.25f, 0.25f, 0.25f}, 1.0f,
                                                           display::ToneMapper::PbrNeutral);
            const unsigned char* mid = at(px, kSize / 2, kSize / 2);
            std::printf("        centre %d %d %d, reference %.1f\n", mid[0], mid[1], mid[2], want.r * 255.0f);
            check(std::abs(mid[0] - want.r * 255.0f) <= 2.0f && mid[0] == mid[1] && mid[1] == mid[2],
                  "an ambient-lit white cube is the CPU reference's grey, to 2/255");
            check(isClear(at(px, 0, 0)), "and the corners stay the clear colour");
        }
        check(r.forwardStats().drawCalls == 1 && r.forwardStats().instances == 1,
              "one cube is one draw of one instance");
        // The rest of the output pass, against the same CPU reference: a
        // grading LUT on the encoded image, then an extended-range output
        // (tone mapped to the peak, linear, scaled), where a LUT is skipped.
        {
            auto lut = std::make_shared<CubeLut>();
            lut->size = 5;
            for (int b = 0; b < 5; ++b)
                for (int g = 0; g < 5; ++g)
                    for (int rr = 0; rr < 5; ++rr)
                        lut->rgb.insert(lut->rgb.end(), {rr / 4.0f * 0.5f, g / 4.0f, 1.0f - b / 4.0f});
            DisplayTransform graded;
            graded.lut = lut;
            r.setDisplayTransform(DisplayView::Backbuffer, graded);
            if (frameOf(px)) {
                const display::Rgb want = display::outputPixel({0.25f, 0.25f, 0.25f}, 1.0f,
                                                               display::ToneMapper::PbrNeutral, lut.get());
                const unsigned char* mid = at(px, kSize / 2, kSize / 2);
                check(std::abs(mid[0] - want.r * 255.0f) <= 2.0f && std::abs(mid[1] - want.g * 255.0f) <= 2.0f &&
                          std::abs(mid[2] - want.b * 255.0f) <= 2.0f,
                      "a grading LUT is applied to the encoded image as the CPU reference (%d %d %d against %.0f %.0f %.0f)",
                      mid[0], mid[1], mid[2], want.r * 255, want.g * 255, want.b * 255);
            }
            DisplayTransform hdrOut = graded;
            hdrOut.output.encoding = display::OutputEncoding::ExtendedLinear;
            hdrOut.output.headroom = 4.0f;
            hdrOut.output.unitScale = 2.0f;
            r.setDisplayTransform(DisplayView::Backbuffer, hdrOut);
            if (frameOf(px)) {
                const display::Rgb want = display::outputPixel({0.25f, 0.25f, 0.25f}, 1.0f,
                                                               display::ToneMapper::PbrNeutral, lut.get(), hdrOut.output);
                const unsigned char* mid = at(px, kSize / 2, kSize / 2);
                check(std::abs(mid[0] - want.r * 255.0f) <= 2.0f && mid[0] == mid[2],
                      "an extended-range output is tone mapped to its peak, linear and scaled, the LUT skipped "
                      "(%d against %.0f)", mid[0], want.r * 255);
            }
            r.setDisplayTransform(DisplayView::Backbuffer, DisplayTransform{});
        }
        // Debug lines (lines.slang): a horizontal line above the cube is its
        // picked colour through the output pass; one behind the cube is
        // hidden where the cube is (depth-tested).
        {
            dbg::DebugDraw dd;
            const dbg::Color green{0, 255, 0, 255};
            dd.line({-3, 1.6f, 0}, {3, 1.6f, 0}, green);    // above the cube
            dd.line({-3, 0.0f, -2}, {3, 0.0f, -2}, green);  // behind it
            r.setDebugDraw(&dd);
            if (frameOf(px)) {
                float vp[16];
                bx::mtxMul(vp, view, proj);
                // The greenest pixel within a row of where the point lands: a
                // line is one pixel thick, and which row rasterises it is the
                // rasteriser's.
                auto pix = [&](float x, float y, float z) {
                    const bx::Vec3 c = bx::mulH({x, y, z}, vp);
                    const int cx = int((c.x * 0.5f + 0.5f) * kSize), cy = int((0.5f - c.y * 0.5f) * kSize);
                    const unsigned char* best = at(px, cx, cy);
                    for (int dy = -1; dy <= 1; ++dy) {
                        const int yy = std::min(std::max(cy + dy, 0), kSize - 1);
                        const unsigned char* p = at(px, cx, yy);
                        if (p[1] - p[0] > best[1] - best[0]) best = p;
                    }
                    return best;
                };
                const unsigned char* above = pix(-2.5f, 1.6f, 0);
                const unsigned char* behindVisible = pix(-2.5f, 0.0f, -2);
                const unsigned char* behindHidden = pix(0.0f, 0.0f, -2);
                check(above[1] > 150 && above[0] < 60, "a debug line is drawn in its colour (%d %d %d)",
                      above[0], above[1], above[2]);
                check(behindVisible[1] > 150 && behindHidden[1] < 150,
                      "one behind the cube shows beside it, and is hidden by it (depth-tested)");
            }
            check(r.forwardStats().debugLineVertices == 4, "its vertices counted (%u)", r.forwardStats().debugLineVertices);
            r.setDebugDraw(nullptr);
        }
        // A material naming a loaded texture: the cube is the texture's colour
        // (times the white factor), through the material's own bind group.
        {
            const uint8_t blue[4] = {0, 0, 255, 255};
            const gpu::TextureHandle bt = gpu::createTexture2D(1, 1, 1, assetlib::kTexRGBA8,
                gpu::ColourSpace::Linear, gpu::copy(blue, 4));
            Material textured = Material::standard(white, 0.7f, 0.0f, textures.addTexture(Texture(bt, 1, 1)));
            const MaterialHandle texMat = materials.addMaterial(std::move(textured));
            c0.set<MeshRenderer>({prims.cube(), texMat});
            if (frameOf(px)) {
                const unsigned char* mid = at(px, kSize / 2, kSize / 2);
                check(mid[2] > mid[0] + 60 && mid[0] == mid[1], "a material's loaded texture colours its cube");
            }
        }
        c0.destruct();

        // Two materials, lit: each draw reads its own material entry.
        Light sun;
        sun.intensity = 3.0f;
        light.set<Light>(sun);   // toward the light is +Z: the faces the camera sees
        flecs::entity left = cubeAt(-1, 0, 0, 0.5f, redMat), right = cubeAt(1, 0, 0, 0.5f, greenMat);
        if (frameOf(px)) {
            const unsigned char* l = at(px, 17, kSize / 2);
            const unsigned char* g = at(px, 47, kSize / 2);
            check(l[0] > l[1] + 120 && l[1] == l[2] && g[1] > g[0] + 120 && g[0] == g[2],
                  "the left cube is its red material, the right its green");
            // Lit, not ambient alone (~126): the face the camera sees is the
            // one the sun lights, so front faces drew and the light counted.
            check(l[0] > 200 && g[1] > 200, "and both are lit by the sun, on the faces toward it");
        }
        check(r.forwardStats().drawCalls == 2 && r.forwardStats().materials == 2,
              "two materials: two draws, two material entries");
        left.destruct();
        right.destruct();

        // Depth: a near red cube in front of a far green one. Red's material
        // sorts first, so the far cube is drawn after it and shows only
        // where the depth test lets it.
        {
            flecs::entity nearE = cubeAt(0, 0, 1, 0.5f, redMat), farE = cubeAt(0, 0, -2, 1.0f, greenMat);
            if (frameOf(px)) {
                const unsigned char* mid = at(px, kSize / 2, kSize / 2);
                check(mid[0] > mid[1] + 120, "the nearer cube hides the farther, drawn after it");
            }
            nearE.destruct();
            farE.destruct();
        }

        // Nine cubes sharing mesh and material are ONE draw of nine instances,
        // each placed by its own entry in the per-draw buffer; and one behind
        // the camera is culled.
        std::vector<flecs::entity> grid;
        for (int gy = -1; gy <= 1; ++gy)
            for (int gx = -1; gx <= 1; ++gx)
                grid.push_back(cubeAt(gx * 1.2f, gy * 1.2f, 0, 0.25f, redMat));
        flecs::entity behind = cubeAt(0, 0, 20, 1, redMat);
        if (frameOf(px)) {
            bool all = true;
            for (int gy = -1; gy <= 1; ++gy)
                for (int gx = -1; gx <= 1; ++gx) {
                    // The cube spans +-1, so +-0.25 here: its face 4.75 away, where
                    // 1.2 world units are 1.2 / (4.75 tan 25deg) of the half-frame.
                    const int x = kSize / 2 + int(gx * 1.2f / (4.75f * 0.4663f) * (kSize / 2));
                    const int y = kSize / 2 - int(gy * 1.2f / (4.75f * 0.4663f) * (kSize / 2));
                    all = all && at(px, x, y)[0] > at(px, x, y)[1] + 120;
                }
            check(all, "each of the nine instances is drawn where its entity is");
            check(isClear(at(px, kSize / 2 + 9, kSize / 2)), "and between them is the clear colour");
        }
        const wgpufwd::Stats st = r.forwardStats();
        std::printf("        considered %u culled %u draws %u instances %u\n", st.considered, st.culled,
                    st.drawCalls, st.instances);
        check(st.drawCalls == 1 && st.instances == 9, "nine cubes of one mesh and material: one draw, nine instances");
        check(st.culled == 1, "the cube behind the camera is culled");
        behind.destruct();

        // A submitted draw (IRenderer::submitDraw) is extracted with the
        // world's, counted until the frame ends.
        float model[16];
        bx::mtxSRT(model, 0.5f, 0.5f, 0.5f, 0, 0, 0, 0, -1.9f, 0);
        r.submitDraw(prims.cube(), greenMat, model);
        check(r.submittedDrawCount() == 1, "a submitted draw is counted");
        if (frameOf(px))
            check(at(px, kSize / 2, 58)[1] > 100, "and drawn below the grid in its material");
        check(r.forwardStats().drawCalls == 2 && r.forwardStats().instances == 10,
              "a draw of its own beside the grid's");
        check(r.submittedDrawCount() == 0, "the frame resets the count");
        for (auto& e : grid) e.destruct();

        // A mesh whose buffers were destroyed is not drawn, and wgpu is not
        // handed a buffer that is gone.
        const Vertex tri[3] = {};
        const uint16_t idx[3] = {0, 1, 2};
        gpu::VertexBufferHandle lostVb = gpu::createVertexBuffer(gpu::copy(tri, sizeof tri), Vertex::kVertexFlags);
        gpu::IndexBufferHandle lostIb = gpu::createIndexBuffer(gpu::copy(idx, sizeof idx), gpu::IndexFormat::U16);
        Mesh lost(lostVb, lostIb, 3);   // the handles kept, the buffers destroyed under them
        gpu::destroy(lostVb);
        gpu::destroy(lostIb);
        lost.boundsMin = {-1, -1, -1};
        lost.boundsMax = {1, 1, 1};
        const MeshHandle lostHandle = assets.addMesh(std::move(lost));
        flecs::entity lostE = world.entity().set<Transform>(Transform{}).set<MeshRenderer>({lostHandle, whiteMat});
        frameOf(px);
        check(r.forwardStats().skippedForeign == 1 && r.forwardStats().drawCalls == 0,
              "a mesh without this renderer's buffers is skipped and counted");
        lostE.destruct();

        // ── Shadows: one directional light casts (world/shadow_setup.h) ─────
        // A cube over a floor, the sun straight down: the floor under the
        // cube is ambient alone, the floor beside it lit. No light has cast
        // so far, so no shadow map has been made (WO-050).
        check(r.shadowMapBytes() == 0 && !r.forwardStats().shadowed, "no shadow map until a light casts");
        {
            const float savedView[16] = {view[0], view[1], view[2], view[3], view[4], view[5], view[6], view[7],
                                         view[8], view[9], view[10], view[11], view[12], view[13], view[14], view[15]};
            viewmath::lookAt(view, {0, 3, 5}, {0, -1, 0}, {0, 1, 0});
            Transform ft;
            ft.position = {0, -1.1f, 0};
            ft.scale = {3, 0.1f, 3};
            flecs::entity floor = world.entity().set<Transform>(ft).set<MeshRenderer>({prims.cube(), whiteMat});
            flecs::entity box = cubeAt(0, 0.5f, 0, 0.4f, whiteMat);
            Transform lt;
            lt.rotation = bx::fromAxisAngle({1, 0, 0}, -1.5707963f);   // shines straight down
            Light down;
            down.intensity = 3.0f;
            down.castShadows = true;
            light.set<Transform>(lt).set<Light>(down);
            // A world point's pixel.
            auto pixelOf = [&](float x, float y, float z, int& px_, int& py_) {
                float vp[16];
                bx::mtxMul(vp, view, proj);
                const bx::Vec3 c = bx::mulH({x, y, z}, vp);
                px_ = int((c.x * 0.5f + 0.5f) * kSize);
                py_ = int((0.5f - c.y * 0.5f) * kSize);
            };
            int ux, uy, sx, sy;
            pixelOf(0, -1, 0.25f, ux, uy);     // under the cube
            pixelOf(1.8f, -1, 0.25f, sx, sy);  // beside it, in the sun
            if (frameOf(px)) {
                const int under = at(px, ux, uy)[0], beside = at(px, sx, sy)[0];
                check(beside > under + 60, "the floor under the cube is in its shadow (%d), beside it lit (%d)",
                      under, beside);
            }
            const wgpufwd::Stats st = r.forwardStats();
            check(st.shadowed && st.shadowDrawCalls == 1 && st.shadowInstances == 2,
                  "the two casters are one instanced shadow draw (%u draws, %u instances)", st.shadowDrawCalls,
                  st.shadowInstances);
            check(r.shadowMapBytes() == 2048ull * 2048 * 4, "the map was made at the project's size when a light cast");
            down.castShadows = false;
            light.set<Light>(down);
            if (frameOf(px))
                check(at(px, ux, uy)[0] > at(px, sx, sy)[0] - 20, "a light that does not cast leaves the floor lit");
            check(!r.forwardStats().shadowed && r.forwardStats().shadowDrawCalls == 0, "and draws no casters");
            floor.destruct();
            box.destruct();
            std::memcpy(view, savedView, sizeof savedView);
        }

        // ── A skinned mesh: its bones move it (vsSkinned) ───────────────────
        // A quad bound wholly to joint 0, and joint 2 (past the skeleton's one
        // bone) on one corner: bone 0 moves it 1.5 to the right, and a joint
        // past the bones reads the last one, not another item's.
        {
            namespace al = assetlib;
            const uint32_t flags = al::VF_POSITION | al::VF_NORMAL | al::VF_JOINTS | al::VF_WEIGHTS;
            const uint32_t stride = al::vertexStride(flags);
            std::vector<uint8_t> vbytes(size_t(stride) * 4);
            const float corners[4][2] = {{-0.3f, -0.3f}, {0.3f, -0.3f}, {0.3f, 0.3f}, {-0.3f, 0.3f}};
            for (int k = 0; k < 4; ++k) {
                uint8_t* v = vbytes.data() + size_t(stride) * k;
                const float pos[3] = {corners[k][0], corners[k][1], 0}, nrm[3] = {0, 0, 1}, w[4] = {1, 0, 0, 0};
                const uint8_t joints[4] = {uint8_t(k == 2 ? 2 : 0), 0, 0, 0};
                std::memcpy(v + al::vertexAttributeOffset(flags, al::VF_POSITION), pos, 12);
                std::memcpy(v + al::vertexAttributeOffset(flags, al::VF_NORMAL), nrm, 12);
                std::memcpy(v + al::vertexAttributeOffset(flags, al::VF_JOINTS), joints, 4);
                std::memcpy(v + al::vertexAttributeOffset(flags, al::VF_WEIGHTS), w, 16);
            }
            const uint16_t qidx[6] = {0, 1, 2, 0, 2, 3};
            Mesh quad(gpu::createVertexBuffer(gpu::copy(vbytes.data(), uint32_t(vbytes.size())), flags),
                      gpu::createIndexBuffer(gpu::copy(qidx, sizeof qidx), gpu::IndexFormat::U16), 6);
            quad.boundsMin = {-3, -3, -3};
            quad.boundsMax = {3, 3, 3};
            const MeshHandle quadHandle = assets.addMesh(std::move(quad));
            Skeleton skel;
            skel.bones.resize(1);
            const SkeletonHandle sh = skeletons.add(std::move(skel));
            SkinnedMesh sm;
            sm.skeleton = sh;
            sm.paletteSlot = anim::skinPalettes().acquire(1);
            sm.hasSkinMatrices = true;
            float* palette = anim::skinPalettes().at(sm.paletteSlot);
            bx::mtxTranslate(palette, 1.5f, 0, 0);
            flecs::entity skinned = world.entity().set<Transform>(Transform{})
                                        .set<MeshRenderer>({quadHandle, whiteMat}).set<SkinnedMesh>(sm);
            int mx, my, ox, oy;
            auto pixelAt = [&](float x, float y, int& px_, int& py_) {
                float vp[16];
                bx::mtxMul(vp, view, proj);
                const bx::Vec3 c = bx::mulH({x, y, 0}, vp);
                px_ = int((c.x * 0.5f + 0.5f) * kSize);
                py_ = int((0.5f - c.y * 0.5f) * kSize);
            };
            pixelAt(1.5f, 0, mx, my);
            pixelAt(0, 0, ox, oy);
            if (frameOf(px))
                check(!isClear(at(px, mx, my)) && isClear(at(px, ox, oy)),
                      "a skinned quad is drawn where its bone moves it, not where its vertices are");
            const wgpufwd::Stats st = r.forwardStats();
            check(st.skinnedDraws == 1 && st.bonesUploaded == 1 && st.drawCalls == 1,
                  "one skinned draw, its one bone uploaded");
            Light caster;
            caster.intensity = 3.0f;
            caster.castShadows = true;
            light.set<Light>(caster);
            frameOf(px);
            check(r.forwardStats().shadowDrawCalls == 1, "and it casts, through the skinned shadow pipeline");
            skinned.destruct();
            anim::skinPalettes().release(sm.paletteSlot);
        }
        light.destruct();
    }

#if ENGINE_WITH_GAME_UI
    // ── A game's UI (WO-148) ───────────────────────────────────────────────
    // What the comparison with bgfx cannot show: offscreen there is no screen
    // UI unless the target is the game's screen; alone it clears black; a Ui
    // never prepared draws nothing; a panel's texture and an image are freed.
    {
        std::ifstream ff(LIBGUI_FONT_PATH, std::ios::binary);
        const std::vector<uint8_t> font((std::istreambuf_iterator<char>(ff)), std::istreambuf_iterator<char>());
        check(!font.empty(), "libgui's font reads");
        world.delete_with<Transform>();
        float view[16], proj[16];
        viewmath::lookAt(view, {0, 0, 5}, {0, 0, 0}, {0, 1, 0});
        viewmath::perspective(proj, 50.0f, 1.0f, 0.1f, 50.0f, r.homogeneousDepth());
        LibguiUi* ui = libgui_ui_new(font.data(), font.size());
        check(!r.prepareUi(ui), "offscreen, a screen UI is refused: there is no screen");
        r.setScreenUiOnGameView(true);
        check(r.prepareUi(ui), "with the offscreen target as the game's screen, it is taken");
        // A red square, 16 to 32 px.
        struct Red { static void paint(LibguiPainter* p, LibguiRect, void*) {
            libgui_painter_rect(p, LibguiRect{16, 16, 16, 16}, LibguiColor{1, 0, 0, 1}, 0.0f);
        } };
        auto build = [&](LibguiUi* u) {
            libgui_begin_frame(u, float(kSize), float(kSize), 1.0f, 1.0f);
            LibguiLayout l{};
            l.width = {LIBGUI_SIZE_FIXED, float(kSize)};
            l.height = {LIBGUI_SIZE_FIXED, float(kSize)};
            libgui_add_leaf(u, libgui_id_from_name("red"), l, 0, LibguiPaintFn{Red::paint, nullptr, nullptr});
            libgui_end_frame(u);
        };
        // A frame of UI each time, as a game submits one every frame.
        auto uiCapture = [&](LibguiUi* u, bool scene) {
            uint64_t size = px.size();
            for (int i = 0; i < 16; ++i) {
                build(u);
                r.submitUi(u);
                if (scene) r.renderToBackbuffer(view, proj, clearA, nullptr);
                const EngResult res = r.readPixels(DisplayView::Scene, px.data(), &size);
                if (res == ENG_OK) return true;
                if (res != ENG_NOT_READY) break;
                r.frame();
            }
            check(false, "the UI frame read back");
            return false;
        };
        if (uiCapture(ui, false))
            check(near(at(px, 24, 24), 255, 0, 0) && near(at(px, 2, 2), 0, 0, 0),
                  "alone, the UI is drawn on black (%d,%d,%d at the square)", at(px, 24, 24)[0], at(px, 24, 24)[1],
                  at(px, 24, 24)[2]);
        check(r.uiPassesDrawn() == 1 && r.uiDrawsDrawn() == 1, "in one UI pass of one draw (%u, %u)",
              r.uiPassesDrawn(), r.uiDrawsDrawn());
        if (uiCapture(ui, true))
            check(near(at(px, 24, 24), 255, 0, 0) && !near(at(px, 2, 2), 0, 0, 0),
                  "over a scene, the square on it and the scene around it");
        LibguiUi* stray = libgui_ui_new(font.data(), font.size());
        libgui_enable_mesh(stray, 1);
        build(stray);
        r.submitUi(stray);
        r.renderToBackbuffer(view, proj, clearA, nullptr);
        r.frame();
        check(r.uiPassesDrawn() == 0, "a Ui never prepared draws nothing");
        libgui_ui_free(stray);

        const uint32_t before = wgpugpu::liveResources();
        LibguiUi* panelUi = libgui_ui_new(font.data(), font.size());
        const uint32_t mat = r.prepareUiPanel(panelUi, 32, 32);
        check(mat != 0 && materials.getMaterial(MaterialHandle{mat}) && wgpugpu::liveResources() == before + 1,
              "a panel: a material, and its texture in the seam");
        check(r.prepareUiPanel(panelUi, 32, 32) == mat, "prepared twice, the same material");
        build(panelUi);
        r.submitUi(panelUi);
        r.renderToBackbuffer(view, proj, clearA, nullptr);
        r.frame();
        check(r.uiPassesDrawn() == 1, "a submitted panel is drawn into its texture");
        r.releaseUi(panelUi);
        check(wgpugpu::liveResources() == before && !materials.getMaterial(MaterialHandle{mat}),
              "released: its texture and material go");
        libgui_ui_free(panelUi);

        const uint8_t rgba[16] = {255, 0, 0, 255, 0, 255, 0, 255, 0, 0, 255, 255, 255, 255, 255, 255};
        const uint64_t image = r.createUiImage(2, 2, rgba);
        check(image != 0 && r.createUiImage(0, 2, rgba) == 0, "a UI image is made; an empty one refused");
        r.destroyUiImage(image);
        r.destroyUiImage(image);   // twice: nothing
        r.releaseUi(ui);
        libgui_ui_free(ui);
        r.setScreenUiOnGameView(false);
    }
#endif

    // The registries still hold the cooked triangle's buffers (and whatever
    // else the test left): shutdown releases each, and closes the seam.
    const uint32_t held = wgpugpu::liveResources();
    r.shutdown();
    check(!gpu::installedBackend() && wgpugpu::liveResources() == 0
              && wgpugpu::releasedAtLastClose() == held,
          "shutdown closes the seam and releases what the loaders still held");
#if WGPU_TEST_COOKS
    check(held >= 2, "the loaded mesh's two buffers were still held then");
#endif
    check(r.gpuErrors() == 0, "wgpu reported no validation error, shutdown included");
    std::printf("%s\n", g_failures ? "wgpu_renderer_test: FAILED" : "wgpu_renderer_test: passed");
    return g_failures ? 1 : 0;
}
