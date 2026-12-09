// librhi_renderer_test — the librhi renderer (forward-librhi, WO-090) draws: a
// librhi device with no window renders into its own target, cleared to the
// camera's colour with one triangle on it, read back through the contract's
// `capture` shape (readPixels) as the other renderers' are. Where the wgpu
// renderer is built too, both draw the same triangle (shaders/triangle.slang)
// and the two pictures are compared. A shader cooked for another renderer is
// refused by name; where the cook stack is built, shaders cooked for librhi
// by the shader cooker (metallibs) draw in place of the built-in triangle,
// and a material's textures reach them by bindless index: fallbacks by name,
// and textures uploaded through the upload seam (librhi_gpu), mips and BC1.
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
#if ENGINE_WITH_GAME_UI
#include <iterator>
#include <libgui.h>
#endif

#include "animation/skeleton_registry.h"
#include "render/asset_registry.h"
#include "render/gpu.h"
#include "render/gpu_backend.h"   // installedBackend
#include "render/librhi/librhi_gpu.h"
#include "render/librhi/librhi_renderer.h"
#include "render/material.h"
#include "render/material_registry.h"
#include "render/texture.h"
#include "render/texture_registry.h"
#if LIBRHI_TEST_WITH_WGPU
#include "render/wgpu/wgpu_renderer.h"
#endif
#include <assetlib/shader_asset.h>
#include <assetlib/texture_asset.h>
#if LIBRHI_TEST_COOKS
#include <cstring>

#include <assetlib/mesh_asset.h>

#include "assets/asset_storage.h"
#include "assets/cookers/mesh/mesh_cooker.h"
#include "assets/cookers/shader/shader_cooker.h"
#include "assets/loaders/mesh_loader.h"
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

    // The camera's clear colour, then the triangle over it: a program in
    // place of the scene (the scene's passes are renderer_compare_test's).
    r.useTriangle();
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
    const std::vector<unsigned char> firstTriangle = px;   // for wgpu's, after shutdown
    std::vector<unsigned char> litMesh;   // the cooked mesh, lit: for wgpu's, after shutdown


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
            r2.useTriangle();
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
        // ── Materials: textures by name, as bindless indices (WO-090) ─────
        // The shader reads baseColor only; the manifest gives baseColor the
        // flat-normal colour and normalMap white, so the picture says which
        // index went to which name. normalMap first: a renderer handing the
        // slots out by position would draw white.
        std::ofstream(dir / "tex.slang")
            << "import librhi.material;\n"
               "struct VsOut { float4 position : SV_Position; float2 uv : TEXCOORD0; };\n"
               "[shader(\"vertex\")] VsOut vsMain(uint i : SV_VertexID) {\n"
               "    float2 p[3] = { float2(-1.0, -1.0), float2(3.0, -1.0), float2(-1.0, 3.0) };\n"
               "    VsOut o; o.position = float4(p[i], 0.0, 1.0); o.uv = p[i] * 0.5 + 0.5; return o;\n}\n"
               "[shader(\"fragment\")] float4 fsMain(VsOut v) : SV_Target {\n"
               "    return materialTexture(MATERIAL_baseColor).Sample(materialSampler(), v.uv);\n}\n";
        assetlib::ShaderAsset tex;
        const bool texCooked = cook("tex", R"({ "renderer": "librhi", "name": "tex", "slang": "tex.slang",
            "samplers": [ { "name": "normalMap", "fallback": "white" },
                          { "name": "baseColor", "fallback": "flatNormal" } ] })", tex)
                               && r.useShader(tex, &why);
        check(texCooked, "a shader reaching two textures through librhi.material is taken");
        if (texCooked && capture(r, px))
            check(near(at(px, kSize / 2, kSize / 2), 128, 128, 255),
                  "with no material, baseColor draws its own fallback (flat normal), not normalMap's");

        Material mat;
        mat.textureBinds.push_back({"", 0, {}, "white", "baseColor"});
        mat.textureBinds.push_back({"", 0, {}, "flatNormal", "normalMap"});
        check(texCooked && r.useMaterial(mat, &why), "a material naming both textures is taken");
        if (texCooked && capture(r, px))
            check(near(at(px, kSize / 2, kSize / 2), 255, 255, 255), "the material's baseColor (white) draws");

        // A loaded texture: uploaded through the seam as the runtime's
        // loaders do, so it is librhi's, and the registry's.
        check(gpu::installedBackend() && std::string(gpu::installedBackend()) == "librhi",
              "while the renderer is up the upload seam is librhi's");
        const uint8_t orange[2 * 2 * 4] = {255, 128, 0, 255, 255, 128, 0, 255,
                                           255, 128, 0, 255, 255, 128, 0, 255};
        const uint32_t liveBefore = librhigpu::liveResources();
        const gpu::TextureHandle th = gpu::createTexture2D(2, 2, 1, assetlib::kTexRGBA8,
            gpu::ColourSpace::Linear, gpu::copy(orange, sizeof orange));
        check(th.valid() && librhigpu::liveResources() == liveBefore + 1,
              "a texture uploads through the seam, into librhi's pool");
        const TextureHandle orangeTex = textures.addTexture(Texture(th, 2, 2));
        Material withTex = mat;
        withTex.textureBinds[0].texture = orangeTex;   // baseColor
        const bool texBound = texCooked && r.useMaterial(withTex, &why);
        if (!texBound) std::printf("        %s\n", why.c_str());
        check(texBound, "a material naming a loaded texture is taken");
        if (texBound && capture(r, px))
            check(near(at(px, kSize / 2, kSize / 2), 255, 128, 0), "the loaded texture is what draws");

        // A mip chain (4x4, 2x2, 1x1: rows 256 bytes apart, levels 512 apart
        // in the staging buffer), mip 0 blue.
        {
            std::vector<uint8_t> chain;
            for (int i = 0; i < 16; ++i) chain.insert(chain.end(), {0, 0, 255, 255});
            for (int i = 0; i < 4; ++i) chain.insert(chain.end(), {255, 0, 0, 255});
            chain.insert(chain.end(), {0, 255, 0, 255});
            const gpu::TextureHandle mh = gpu::createTexture2D(4, 4, 3, assetlib::kTexRGBA8,
                gpu::ColourSpace::Linear, gpu::copy(chain.data(), uint32_t(chain.size())));
            Material withMips = withTex;
            withMips.textureBinds[0].texture = textures.addTexture(Texture(mh, 4, 4));
            const bool bound = mh.valid() && r.useMaterial(withMips, &why);
            check(bound, "a texture with its mip chain uploads and is taken");
            if (bound && capture(r, px))
                check(near(at(px, kSize / 2, kSize / 2), 0, 0, 255), "it draws mip 0's blue");
            textures.removeTexture(withMips.textureBinds[0].texture);
        }
        // BC1, one 4x4 block of pure red: a compressed format reaches librhi.
        const uint8_t redBlock[8] = {0x00, 0xF8, 0x00, 0xF8, 0, 0, 0, 0};
        if (gpu::textureFormatSupported(assetlib::kTexBC1, gpu::ColourSpace::Linear)) {
            const gpu::TextureHandle bh = gpu::createTexture2D(4, 4, 1, assetlib::kTexBC1,
                gpu::ColourSpace::Linear, gpu::copy(redBlock, sizeof redBlock));
            Material withBc = withTex;
            withBc.textureBinds[0].texture = textures.addTexture(Texture(bh, 4, 4));
            const bool bcBound = bh.valid() && r.useMaterial(withBc, &why);
            check(bcBound, "a BC1 texture uploads and is taken");
            if (bcBound && capture(r, px))
                check(near(at(px, kSize / 2, kSize / 2), 255, 0, 0), "it draws its red");
            textures.removeTexture(withBc.textureBinds[0].texture);
        } else {
            std::printf("  note  this device samples no BC1: not tried\n");
        }
        check(!gpu::textureFormatSupported(assetlib::kTexASTC4x4, gpu::ColourSpace::Linear),
              "ASTC, which librhi has no format for, cannot be uploaded");
        check(librhigpu::failedUploads() == 0, "no upload failed");

        check(textures.removeTexture(orangeTex) && !r.useMaterial(withTex, &why)
                  && why.find("baseColor") != std::string::npos,
              "once the registry drops it, a material naming it is refused");
        check(librhigpu::liveResources() == liveBefore, "and the seam released it");
        Material odd = mat;
        odd.textureBinds[0].fallback = "magenta";
        check(!r.useMaterial(odd, &why) && why.find("magenta") != std::string::npos,
              "an unknown fallback is refused by name");
        check(r.useMaterial(mat, &why), "and the fallbacks still bind");

        // One left alive: shutdown's close releases it.
        gpu::createTexture2D(2, 2, 1, assetlib::kTexRGBA8, gpu::ColourSpace::Linear,
                             gpu::copy(orange, sizeof orange));

        // ── Meshes: pulled by index, the layout the cooked flags (WO-090) ──
        // A triangle the mesh cooker cooks from an .obj, loaded by the
        // runtime's own loader, which uploads it through the seam: librhi's.
        // The shader draws it flat and colours it with its normal, so the
        // picture says the normal was read from where the flags put it.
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
        bool meshCooked = mres.success && assetlib::loadMesh(tri3, mctx.outputPath);
        AssetStorage storage{assets, textures, materials};
        const MeshHandle triHandle = meshCooked
            ? MeshBinaryLoader::load(mctx.outputPath, (dir / "tri.obj").string(), storage) : MeshHandle{};
        const Mesh* triMesh = assets.getMesh(triHandle);
        check(triMesh && triMesh->vbh.valid() && triMesh->ibh.valid()
                  && librhigpu::vertexBuffer(nullptr, triMesh->vbh).buffer.generation == 0,
              "the runtime's mesh loader uploads it through the seam");
        meshCooked = meshCooked && triMesh;
        auto useTri = [&] { return r.useMesh(triMesh->vbh, triMesh->ibh, triMesh->indexCount, &why); };
        const char* kLit =
            "import librhi.mesh;\nimport rhi.indirect;\n"
            "struct VsOut { float4 position : SV_Position; float3 normal : NORMAL; };\n"
            "[shader(\"vertex\")] VsOut vsMain(uint id : SV_VertexID) {\n"
            "    uint v = rhi_vertexIndex(id);\n"
            "    VsOut o; o.position = float4(meshPosition(v).xy, 0.5, 1.0); o.normal = meshNormal(v); return o;\n}\n"
            "[shader(\"fragment\")] float4 fsMain(VsOut v) : SV_Target {\n"
            "    return float4(abs(v.normal), 1.0);\n}\n";
        std::ofstream(dir / "lit.slang") << kLit;
        assetlib::ShaderAsset lit;
        const bool litCooked = cook("lit", R"({ "renderer": "librhi", "name": "lit", "slang": "lit.slang",
                                               "vertexInputs": ["POSITION", "NORMAL"] })", lit);
        check(litCooked && lit.vertexInputs.size() == 2 && lit.vertexInputs[1].attribute == assetlib::VF_NORMAL,
              "a shader's cook records the vertex attributes it lists");
        const bool drawsMesh = meshCooked && litCooked && r.useShader(lit, &why) && useTri();
        if (!drawsMesh) std::printf("        %s\n", why.c_str());
        check(drawsMesh, "the cooked mesh is taken");
        if (drawsMesh && capture(r, px)) {
            float n[3];
            std::memcpy(n, tri3.vertexData.data()
                           + assetlib::vertexAttributeOffset(tri3.header.vertexFlags, assetlib::VF_NORMAL),
                        sizeof n);
            const unsigned char* c = at(px, kSize / 2, kSize / 2);
            std::printf("        centre: %d %d %d (normal %.2f %.2f %.2f)\n", c[0], c[1], c[2], n[0], n[1], n[2]);
            check(near(c, int(std::abs(n[0]) * 255 + 0.5f), int(std::abs(n[1]) * 255 + 0.5f),
                       int(std::abs(n[2]) * 255 + 0.5f)),
                  "it draws, coloured by the normal its cooked file carries");
            check(near(at(px, 1, 1), 64, 128, 191), "and only the triangle: a corner is the clear colour");
            litMesh = px;
        }

        // Another layout: position, normal, colour (no tangent, no uv). The
        // colour sits at byte 24, where the engine's own vertex has its
        // tangent: a shader assuming that vertex would read floats as it.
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
        bool pcFile = assetlib::saveMesh(pc, dir / "pc.cmesh") && assetlib::loadMesh(pcRead, dir / "pc.cmesh");
        gpu::VertexBufferHandle pcVb = gpu::createVertexBuffer(
            gpu::copy(pcRead.vertexData.data(), uint32_t(pcRead.vertexData.size())), pcRead.header.vertexFlags);
        gpu::IndexBufferHandle pcIb = gpu::createIndexBuffer(
            gpu::copy(pcRead.indexData.data(), uint32_t(pcRead.indexData.size())), gpu::IndexFormat::U16);
        pcFile = pcFile && pcVb.valid() && pcIb.valid();
        auto usePc = [&] { return r.useMesh(pcVb, pcIb, 3, &why); };
        std::ofstream(dir / "tint.slang")
            << "import librhi.mesh;\nimport rhi.indirect;\n"
               "struct VsOut { float4 position : SV_Position; float4 colour : COLOR; };\n"
               "[shader(\"vertex\")] VsOut vsMain(uint id : SV_VertexID) {\n"
               "    uint v = rhi_vertexIndex(id);\n"
               "    VsOut o; o.position = float4(meshPosition(v).xy, 0.5, 1.0); o.colour = meshColor(v); return o;\n}\n"
               "[shader(\"fragment\")] float4 fsMain(VsOut v) : SV_Target { return v.colour; }\n";
        assetlib::ShaderAsset tint;
        const bool tintCooked = cook("tint", R"({ "renderer": "librhi", "name": "tint", "slang": "tint.slang",
                                                 "vertexInputs": ["POSITION", "COLOR"] })", tint);
        // The lit shader reads no colour: this mesh is fine for it too, so
        // take the mesh first, then the shader (the other order of the two).
        const bool drawsPc = pcFile && tintCooked && usePc() && r.useShader(tint, &why);
        if (!drawsPc) std::printf("        %s\n", why.c_str());
        check(drawsPc, "a mesh of another layout, then a shader reading its colour, are taken");
        if (drawsPc && capture(r, px))
            check(near(at(px, kSize / 2, kSize / 2), 255, 0, 255) && near(at(px, 0, 0), 255, 0, 255),
                  "the colour is read from where the flags put it (byte 24), as unorm8");

        // Disagreements, refused by the attribute's semantic.
        std::ofstream(dir / "tan.slang")
            << "import librhi.mesh;\nimport rhi.indirect;\n"
               "[shader(\"vertex\")] float4 vsMain(uint id : SV_VertexID) : SV_Position {\n"
               "    uint v = rhi_vertexIndex(id);\n"
               "    return float4(meshPosition(v).xy + meshTangent(v).xy * 0.0, 0.5, 1.0);\n}\n"
               "[shader(\"fragment\")] float4 fsMain() : SV_Target { return 1.0; }\n";
        assetlib::ShaderAsset tan;
        const bool tanCooked = cook("tan", R"({ "renderer": "librhi", "name": "tan", "slang": "tan.slang",
                                               "vertexInputs": ["POSITION", "TANGENT"] })", tan);
        check(tanCooked && !r.useShader(tan, &why) && why.find("TANGENT") != std::string::npos,
              "a shader reading a tangent the current mesh lacks is refused by its semantic");
        check(meshCooked && !useTri() && why.find("COLOR") != std::string::npos,
              "a mesh without the colour the current shader reads is refused, naming COLOR");
        check(meshCooked && r.useShader(lit, &why) && useTri() && tanCooked && r.useShader(tan, &why),
              "the tangent shader is taken once the mesh carries a tangent");
        check(pcFile && !usePc() && why.find("TANGENT") != std::string::npos,
              "and a mesh without one is then refused, by the same name");
        check(!r.useMesh(pcVb, pcIb, 4, &why) && why.find("indices") != std::string::npos,
              "a draw of more indices than the buffer holds is refused");
        // A mesh destroyed while it is drawn: not drawn, no validation error.
        check(r.useShader(lit, &why) && usePc(), "the colour mesh again, with the lit shader");
        gpu::destroy(pcVb);
        gpu::destroy(pcIb);
        const uint32_t errorsBefore = r.gpuErrors();
        if (capture(r, px))
            check(near(at(px, kSize / 2, kSize / 2), 64, 128, 191) && r.gpuErrors() == errorsBefore,
                  "a mesh destroyed after it was taken is not drawn, and librhi reports nothing");
        check(!usePc() && why.find("not librhi's") != std::string::npos, "and taking it again is refused");
        // A shader reading an attribute its .shader does not list: no cook.
        std::ofstream(dir / "unlisted.slang") << kLit;
        assetlib::ShaderAsset unlisted;
        check(!cook("unlisted", R"({ "renderer": "librhi", "name": "unlisted", "slang": "unlisted.slang",
                                     "vertexInputs": ["POSITION"] })", unlisted),
              "a shader reading NORMAL its .shader does not list fails the cook (meshNormal undefined)");

        r.useTriangle();   // the triangle again, for what follows; no mesh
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
    check(r.submittedDrawCount() == 0, "a draw of no mesh is not taken");
    r.frame();
    check(r.submittedDrawCount() == 0, "the frame resets the count");

#if ENGINE_WITH_GAME_UI
    // ── A game's UI (WO-153) ───────────────────────────────────────────────
    // What the comparison with wgpu cannot show: offscreen there is no screen
    // UI unless the target is the game's screen; alone it clears black; a Ui
    // never prepared draws nothing; a panel's texture and an image are freed.
    {
        r.useScene();
        std::ifstream ff(LIBGUI_FONT_PATH, std::ios::binary);
        const std::vector<uint8_t> font((std::istreambuf_iterator<char>(ff)), std::istreambuf_iterator<char>());
        check(!font.empty(), "libgui's font reads");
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
                if (scene) r.renderToBackbuffer(kIdentity, kIdentity, clearA, nullptr);
                const EngResult res = r.readPixels(DisplayView::Scene, px.data(), &size);
                if (res == ENG_OK) return true;
                if (res != ENG_NOT_READY) break;
                r.frame();
            }
            check(false, "the UI frame read back");
            return false;
        };
        if (uiCapture(ui, false))
            check(near(at(px, 24, 24), 255, 0, 0) && near(at(px, 2, 2), 0, 0, 0), "alone, the UI is drawn on black");
        check(r.uiPassesDrawn() == 1 && r.uiDrawsDrawn() == 1, "in one UI pass of one draw");
        if (uiCapture(ui, true))
            check(near(at(px, 24, 24), 255, 0, 0) && !near(at(px, 2, 2), 0, 0, 0),
                  "over a scene, the square on it and the scene around it");
        LibguiUi* stray = libgui_ui_new(font.data(), font.size());
        libgui_enable_mesh(stray, 1);
        build(stray);
        r.submitUi(stray);
        r.renderToBackbuffer(kIdentity, kIdentity, clearA, nullptr);
        r.frame();
        check(r.uiPassesDrawn() == 0, "a Ui never prepared draws nothing");
        libgui_ui_free(stray);

        const uint32_t before = librhigpu::liveResources();
        LibguiUi* panelUi = libgui_ui_new(font.data(), font.size());
        const uint32_t mat = r.prepareUiPanel(panelUi, 32, 32);
        check(mat != 0 && materials.getMaterial(MaterialHandle{mat}) && librhigpu::liveResources() == before + 1,
              "a panel: a material, and its texture in the seam");
        check(r.prepareUiPanel(panelUi, 32, 32) == mat, "prepared twice, the same material");
        build(panelUi);
        r.submitUi(panelUi);
        r.renderToBackbuffer(kIdentity, kIdentity, clearA, nullptr);
        r.frame();
        check(r.uiPassesDrawn() == 1, "a submitted panel is drawn into its texture");
        r.releaseUi(panelUi);
        check(librhigpu::liveResources() == before && !materials.getMaterial(MaterialHandle{mat}),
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
        check(r.gpuErrors() == 0, "the UI drew with no validation error");
    }
#endif

    // Many frames offscreen: two in flight, never a third (the wait), and no
    // validation error from reusing the target.
    for (int i = 0; i < 60; ++i) r.frame();
    check(r.gpuErrors() == 0, "sixty more frames: no validation error");

    const uint32_t stillInSeam = librhigpu::liveResources();
    r.shutdown();
    check(r.gpuErrors() == 0, "librhi reported no validation error, shutdown included");
#if LIBRHI_TEST_COOKS
    // The texture left alive, and the loaded mesh's two buffers.
    check(!gpu::installedBackend() && stillInSeam == 3 && librhigpu::releasedAtLastClose() == stillInSeam,
          "shutdown closed the seam, releasing what was still in it");
#endif
    check(r.readPixels(DisplayView::Scene, px.data(), nullptr) == ENG_ERROR_INVALID_ARGUMENT,
          "after shutdown a call is answered, not a crash");

#if LIBRHI_TEST_WITH_WGPU
    // The same shader source on the second renderer: the same picture. After
    // librhi's shutdown, so each renderer has the upload seam while it is up.
    {
        WgpuRenderer w;
        if (w.init(nullptr, kSize, kSize, world, assets, textures, materials, skeletons)) {
            w.useTriangle();
            w.renderToBackbuffer(kIdentity, kIdentity, clearA, nullptr);
            std::vector<unsigned char> wpx(firstTriangle.size());
            if (capture(w, wpx)) {
                int worst = 0, off = 0;
                for (size_t i = 0; i < firstTriangle.size(); ++i) {
                    const int d = std::abs(int(firstTriangle[i]) - int(wpx[i]));
                    worst = d > worst ? d : worst;
                    off += d > 2;
                }
                std::printf("        against wgpu: worst channel difference %d, %d channels past 2/255\n",
                            worst, off);
                check(off == 0, "the triangle matches wgpu's within 2/255 in every channel");
            }
#if LIBRHI_TEST_COOKS
            // The same cooked mesh, loaded again by the runtime's loader onto
            // wgpu, drawn by wgpu's own lit shader: the same picture.
            if (!litMesh.empty()) {
                namespace fs = std::filesystem;
                const fs::path dir = fs::temp_directory_path() / "engine_librhi_renderer_test_wgpu";
                std::error_code ec;
                fs::remove_all(dir, ec);
                fs::create_directories(dir, ec);
                std::ofstream(dir / "tri.obj")
                    << "v -0.9 -0.9 0\nv 0.9 -0.9 0\nv 0 0.9 0\n"
                       "vt 0 0\nvt 1 0\nvt 0.5 1\nvn 0 0 1\n"
                       "f 1/1/1 2/2/1 3/3/1\n";
                std::ofstream(dir / "lit.slang")
                    << "struct VsIn { float3 position : POSITION; float3 normal : NORMAL; };\n"
                       "struct VsOut { float4 position : SV_Position; float3 normal : NORMAL; };\n"
                       "[shader(\"vertex\")] VsOut vsMain(VsIn i) {\n"
                       "    VsOut o; o.position = float4(i.position.xy, 0.5, 1.0); o.normal = i.normal; return o;\n}\n"
                       "[shader(\"fragment\")] float4 fsMain(VsOut v) : SV_Target {\n"
                       "    return float4(abs(v.normal), 1.0);\n}\n";
                std::ofstream(dir / "lit.shader") << R"({ "renderer": "wgpu", "name": "lit", "slang": "lit.slang" })";
                assetlib::CookContext mctx, sctx;
                mctx.sourcePath = dir / "tri.obj";
                mctx.outputPath = dir / "tri.cmesh";
                sctx.sourcePath = dir / "lit.shader";
                sctx.outputPath = dir / "lit.cshader";
                assetlib::ShaderAsset wlit;
                ShaderCooker cooker;
                AssetRegistry wassets;
                AssetStorage wstorage{wassets, textures, materials};
                const bool ok = MeshCooker{}.cook(mctx).success && cooker.cook(sctx).success
                                && assetlib::loadShader(wlit, sctx.outputPath);
                const Mesh* m = ok ? wassets.getMesh(MeshBinaryLoader::load(mctx.outputPath, "tri.obj", wstorage))
                                   : nullptr;
                std::string why;
                const bool drawn = m && w.useShader(wlit, &why) && w.useMesh(m->vbh, m->ibh, m->indexCount, &why);
                std::vector<unsigned char> wpx(litMesh.size());
                if (drawn && capture(w, wpx)) {
                    int off = 0;
                    for (size_t i = 0; i < litMesh.size(); ++i) off += std::abs(int(litMesh[i]) - int(wpx[i])) > 2;
                    std::printf("        the cooked mesh against wgpu: %d channels past 2/255\n", off);
                    check(off == 0, "the same cooked mesh draws the same on librhi and wgpu");
                } else {
                    check(false, "wgpu draws the same cooked mesh");
                    std::printf("        %s\n", why.c_str());
                }
                fs::remove_all(dir, ec);
            }
#endif
            w.shutdown();
        } else {
            std::printf("  note  no wgpu device, so no comparison: %s\n", w.initError().c_str());
        }
    }
#endif
    std::printf("%s\n", g_failures ? "librhi_renderer_test: FAILED" : "librhi_renderer_test: passed");
    return g_failures ? 1 : 0;
}
