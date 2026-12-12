// ── slang_shader_cook_test — a .shader cooked through slangc (WO-146, WO-147) ─
//
// Runs slangc, so it is registered only where the build found the pinned one
// (cmake/EngineSlang.cmake): it never skips. shader_cooker_test stays the
// compiler-free half.
//
// What it holds the cook to:
//   - a Slang .shader cooks to a .cshader named for the wgpu renderer, with
//     its entry points, one WGSL variant per feature combination, each stage's
//     WGSL holding its own entry point and not the other's;
//   - a feature's define reaches slangc (the two variants differ);
//   - the key moves when an imported Slang module changes, and names slangc's
//     version;
//   - a bgfx shader is never given the wgsl profile, nor a wgpu one bgfx's;
//   - the engine's standard.shader cooks for bgfx: bgfx's container for each
//     profile this host cooks, its declared interface checked against the
//     container's uniform table, and the same bytes the built-in program has;
//   - a Slang error fails the cook with slangc's message;
//   - parameters on a Slang shader are refused (nothing could check them yet);
//   - its textures are declared by name and checked against Slang's
//     reflection; the cooked shader carries every binding, and each declared
//     texture's binding is the shader's own; a feature may not change them;
//   - librhi's (WO-090): a metallib per stage on a Mac, librhi's own modules
//     importable, and a global of the shader's own or a vertex input refused
//     by name (librhi is bindless and has no vertex buffers).
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>

#include <assetlib/ddc.h>
#include <assetlib/mesh_asset.h>
#include <assetlib/shader_asset.h>

#include "assets/cookers/shader/shader_cooker.h"
#include "assets/cookers/shader/shader_manifest.h"
#include "assets/cookers/shader/slangc_invoke.h"

namespace fs = std::filesystem;

static int g_failures = 0;
#define CHECK(cond, ...) do {                                       \
    if (!(cond)) { std::printf("  FAIL  " __VA_ARGS__);             \
                   std::printf("  (%s:%d)\n", __FILE__, __LINE__);  \
                   ++g_failures; }                                   \
    else { std::printf("  ok    " __VA_ARGS__); std::printf("\n"); } \
} while (0)

static void write(const fs::path& p, const std::string& text) {
    std::ofstream f(p, std::ios::binary | std::ios::trunc);
    f << text;
}

static std::string slice(const assetlib::ShaderAsset& sh, uint32_t off, uint32_t size) {
    return std::string(reinterpret_cast<const char*>(sh.blob.data()) + off, size);
}

static std::string keyOf(ShaderCooker& c, const fs::path& source) {
    assetlib::CookContext ctx;
    ctx.sourcePath = source;
    assetlib::DdcKeyInputs in;
    in.cookerId = c.id();
    in.cookerVersion = c.version();
    in.settings = c.settingsFingerprint(ctx).value;
    in.sourceHash = assetlib::blake3File(source);
    for (const auto& p : c.declaredInputs(ctx))
        in.depHashes.push_back(p.generic_string() + "@" + assetlib::blake3File(p));
    return assetlib::computeDdcKey(in);
}

int main() {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    std::printf("slang_shader_cook_test\n");

    const fs::path exe = shadercook::findSlangc();
    CHECK(!exe.empty(), "slangc found (%s)", exe.string().c_str());
    CHECK(shadercook::slangcVersion(exe) == "2026.19", "slangc is the pinned 2026.19 (DR-0013), "
          "says '%s'", shadercook::slangcVersion(exe).c_str());
    if (exe.empty()) return 1;

    std::error_code ec;
    const fs::path dir = fs::temp_directory_path() / "engine_slang_cook_test";
    fs::remove_all(dir, ec);
    fs::create_directories(dir, ec);

    // A module the shader imports, so the dependency walk has something to find.
    write(dir / "tint.slang",
          "module tint;\n"
          "public float3 tint(float3 c) {\n"
          "#ifdef WARM\n"
          "    return c * float3(1.0, 0.8, 0.6);\n"
          "#else\n"
          "    return c;\n"
          "#endif\n"
          "}\n");
    write(dir / "flat.slang",
          "import tint;\n"
          "struct VsOut { float4 position : SV_Position; float3 colour : COLOR; };\n"
          "[shader(\"vertex\")]\n"
          "VsOut vertexMain(uint i : SV_VertexID) {\n"
          "    VsOut o; o.position = float4(float(i), 0.0, 0.0, 1.0); o.colour = float3(1.0);\n"
          "    return o;\n"
          "}\n"
          "[shader(\"fragment\")]\n"
          "float4 fragmentMain(VsOut v) : SV_Target { return float4(tint(v.colour), 1.0); }\n");
    write(dir / "flat.shader",
          R"({ "renderer": "wgpu", "name": "flat", "slang": "flat.slang",
               "vertexEntry": "vertexMain", "fragmentEntry": "fragmentMain",
               "features": [ { "name": "WARM" } ] })");

    ShaderCooker cooker;
    {
        assetlib::CookContext ctx;
        ctx.sourcePath = dir / "flat.shader";
        ctx.outputPath = dir / "flat.cshader";
        const assetlib::CookResult r = cooker.cook(ctx);
        CHECK(r.success, "a Slang .shader cooks (%s)", r.error.c_str());

        assetlib::ShaderAsset sh;
        CHECK(assetlib::loadShader(sh, ctx.outputPath), "the .cshader loads");
        CHECK(sh.name == "flat" && sh.renderer == "wgpu", "it is named for the wgpu renderer "
              "('%s')", sh.renderer.c_str());
        CHECK(sh.vsEntry == "vertexMain" && sh.fsEntry == "fragmentMain", "its entry points kept");
        CHECK(sh.variants.size() == 2, "one variant per feature combination (%zu)", sh.variants.size());
        const assetlib::ShaderVariant* plain = sh.find(0, assetlib::kProfileWgsl);
        const assetlib::ShaderVariant* warm = sh.find(1, assetlib::kProfileWgsl);
        CHECK(plain && warm, "both are WGSL");
        if (plain && warm) {
            const std::string vs = slice(sh, plain->vsOffset, plain->vsSize);
            const std::string fs = slice(sh, plain->fsOffset, plain->fsSize);
            CHECK(vs.find("@vertex") != std::string::npos && vs.find("fn vertexMain") != std::string::npos
                  && vs.find("fragmentMain") == std::string::npos,
                  "the vertex slice is WGSL with its entry point only");
            CHECK(fs.find("@fragment") != std::string::npos && fs.find("fn fragmentMain") != std::string::npos
                  && fs.find("vertexMain") == std::string::npos,
                  "the fragment slice likewise");
            CHECK(slice(sh, warm->fsOffset, warm->fsSize) != fs,
                  "the WARM define reached slangc: its variant differs");
        }
        for (const auto& v : sh.variants)
            CHECK(std::string(assetlib::profileRenderer(v.profile)) == "wgpu",
                  "no bgfx profile in a wgpu cook (%s)", assetlib::profileName(v.profile));
    }

    // ── the key ─────────────────────────────────────────────────────────────
    {
        assetlib::CookContext ctx;
        ctx.sourcePath = dir / "flat.shader";
        const std::string fp = cooker.settingsFingerprint(ctx).value;
        CHECK(fp.find("slangc=2026.19") != std::string::npos, "the key names slangc's version (%s)",
              fp.c_str());
        bool importDeclared = false;
        for (const auto& p : cooker.declaredInputs(ctx))
            if (p.filename() == "tint.slang") importDeclared = true;
        CHECK(importDeclared, "the imported module is a declared input");
        const std::string k0 = keyOf(cooker, dir / "flat.shader");
        { std::ofstream f(dir / "tint.slang", std::ios::app); f << "\n// edited\n"; }
        CHECK(keyOf(cooker, dir / "flat.shader") != k0, "editing the imported module re-keys it");
    }

    // ── one shader, one renderer ────────────────────────────────────────────
    {
        const auto bgfx = ShaderCooker::profilesFor("bgfx");
        const auto wgpu = ShaderCooker::profilesFor("wgpu");
        bool clean = !bgfx.empty() && wgpu.size() == 1 && wgpu[0] == assetlib::kProfileWgsl;
        for (uint32_t p : bgfx) clean = clean && p != assetlib::kProfileWgsl;
        CHECK(clean, "bgfx's profiles exclude wgsl, and wgpu's is wgsl alone");
    }

    // ── bgfx's, from Slang (WO-147) ────────────────────────────────────────
    {
        assetlib::CookContext ctx;
        ctx.sourcePath = fs::path(ENGINE_SOURCE_DIR) / "shaders" / "standard.shader";
        ctx.outputPath = dir / "standard.cshader";
        const assetlib::CookResult r = cooker.cook(ctx);
        CHECK(r.success, "the engine's standard.shader cooks for bgfx (%s)", r.error.c_str());
        assetlib::ShaderAsset sh;
        CHECK(assetlib::loadShader(sh, ctx.outputPath) && sh.renderer == "bgfx",
              "it is named for bgfx ('%s')", sh.renderer.c_str());
        const auto profiles = ShaderCooker::profilesFor("bgfx");
        CHECK(sh.variants.size() == profiles.size(), "a variant per bgfx profile cooked here (%zu)",
              sh.variants.size());
        for (const auto& v : sh.variants) {
            const uint8_t* vs = sh.blob.data() + v.vsOffset;
            const uint8_t* fs = sh.blob.data() + v.fsOffset;
            CHECK(v.vsSize > 16 && v.fsSize > 16 && vs[0] == 'V' && vs[1] == 'S' && vs[2] == 'H'
                  && fs[0] == 'F' && fs[1] == 'S' && fs[2] == 'H' && vs[3] == 14 && fs[3] == 14,
                  "%s: bgfx's container, version 14, a vertex and a fragment shader",
                  assetlib::profileName(v.profile));
        }
        // The built-in program's bytes are the same source through the same
        // flags (cmake/EngineSlang.cmake): the cook and the build must agree.
#if defined(__APPLE__)
        const uint32_t here = assetlib::kProfileMetal;
#elif defined(_WIN32)
        const uint32_t here = assetlib::kProfileDxbc;
#else
        const uint32_t here = assetlib::kProfileSpirv;
#endif
        if (const assetlib::ShaderVariant* v = sh.find(0, here)) {
            std::ifstream f(fs::path(ENGINE_BUILD_SHADER_DIR) /
                                (here == assetlib::kProfileMetal ? "metal" : here == assetlib::kProfileDxbc ? "dxbc" : "spirv") /
                                "fs_triangle.bin.h");
            const std::string header((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
            std::string bytes;
            char hex[8];
            for (uint32_t i = 0; i < v->fsSize; ++i) {
                std::snprintf(hex, sizeof hex, "0x%02x,", sh.blob[v->fsOffset + i]);
                bytes += hex;
            }
            std::string flat;
            for (char c : header) if (c != '\n' && c != ' ' && c != '\t') flat += c;
            CHECK(!header.empty() && flat.find(bytes) != std::string::npos,
                  "the cooked fragment shader is the built-in fs_triangle's bytes (%s)",
                  assetlib::profileName(here));
        } else {
            CHECK(false, "a %s variant was cooked", assetlib::profileName(here));
        }
    }

    // ── textures, by name, bound where the shader puts them ────────────────
    const char* kTexSlang =
        "Texture2D normalMap;\n"
        "Texture2D baseColor;\n"
        "SamplerState linearSampler;\n"
        "#ifdef EXTRA\n"
        "Texture2D extra;\n"
        "#endif\n"
        "struct VsOut { float4 position : SV_Position; float2 uv : TEXCOORD0; };\n"
        "[shader(\"vertex\")] VsOut vsMain(uint i : SV_VertexID) {\n"
        "    VsOut o; o.position = float4(float(i), 0.0, 0.0, 1.0); o.uv = float2(0.5); return o;\n}\n"
        "[shader(\"fragment\")] float4 fsMain(VsOut v) : SV_Target {\n"
        "    float4 c = baseColor.Sample(linearSampler, v.uv);\n"
        "#ifdef EXTRA\n"
        "    c += extra.Sample(linearSampler, v.uv);\n"
        "#endif\n"
        "    return c;\n}\n";
    write(dir / "tex.slang", kTexSlang);
    {
        write(dir / "tex.shader", R"({ "renderer": "wgpu", "name": "tex", "slang": "tex.slang",
            "samplers": [ { "name": "baseColor", "fallback": "white" },
                          { "name": "normalMap", "fallback": "flatNormal" } ] })");
        assetlib::CookContext ctx;
        ctx.sourcePath = dir / "tex.shader";
        ctx.outputPath = dir / "tex.cshader";
        const assetlib::CookResult r = cooker.cook(ctx);
        CHECK(r.success, "a Slang shader declaring its textures cooks (%s)", r.error.c_str());
        assetlib::ShaderAsset sh;
        CHECK(assetlib::loadShader(sh, ctx.outputPath), "and loads");
        auto bindingOf = [&](const char* n) -> const assetlib::ShaderBinding* {
            for (const auto& b : sh.bindings) if (b.name == n) return &b;
            return nullptr;
        };
        const auto* nm = bindingOf("normalMap");
        const auto* bc = bindingOf("baseColor");
        const auto* ls = bindingOf("linearSampler");
        CHECK(sh.bindings.size() == 3 && nm && bc && ls, "every global resource is a binding (%zu), "
              "the one the fragment stage never reads included", sh.bindings.size());
        CHECK(nm && bc && ls && nm->kind == assetlib::kBindTexture2D && bc->kind == assetlib::kBindTexture2D
              && ls->kind == assetlib::kBindSampler, "kinds read: two textures, one sampler");
        CHECK(nm && bc && ls && nm->binding != bc->binding && bc->binding != ls->binding
              && nm->group == 0, "distinct bindings in group 0");
        const auto* sbc = sh.findSampler("baseColor");
        const auto* snm = sh.findSampler("normalMap");
        CHECK(sbc && snm && bc && nm && sbc->stage == bc->binding && snm->stage == nm->binding
              && sbc->uniform.empty() && sbc->fallback == "white",
              "each declared texture binds where the shader put it, not where the manifest lists it");
    }
    {
        write(dir / "missing.shader", R"({ "renderer": "wgpu", "name": "missing", "slang": "tex.slang",
            "samplers": [ { "name": "emissive" } ] })");
        assetlib::CookContext ctx;
        ctx.sourcePath = dir / "missing.shader";
        ctx.outputPath = dir / "missing.cshader";
        const assetlib::CookResult r = cooker.cook(ctx);
        CHECK(!r.success && r.error.find("emissive") != std::string::npos
              && r.error.find("baseColor") != std::string::npos,
              "a declared texture the shader lacks fails the cook, naming what it has: %s",
              r.error.c_str());
    }
    {
        write(dir / "moves.shader", R"({ "renderer": "wgpu", "name": "moves", "slang": "tex.slang",
            "features": [ { "name": "EXTRA" } ] })");
        assetlib::CookContext ctx;
        ctx.sourcePath = dir / "moves.shader";
        ctx.outputPath = dir / "moves.cshader";
        const assetlib::CookResult r = cooker.cook(ctx);
        CHECK(!r.success && r.error.find("different resources") != std::string::npos,
              "a feature that adds a texture fails the cook: %s", r.error.c_str());
    }

    // ── vertex inputs (WO-146): which cooked attribute at which location ────
    {
        // A struct input beside a loose one. slangc 2026.19's reflection gives
        // position 0, uv1 1, colour 2, normal 3, while the WGSL it writes puts
        // normal at 0 and position at 2: the cook takes the WGSL's.
        write(dir / "mixed.slang",
              "struct VsIn { float3 position : POSITION; float2 uv1 : TEXCOORD1; float4 c : COLOR; };\n"
              "[shader(\"vertex\")] float4 vsMain(VsIn i, float3 n : NORMAL) : SV_Position {\n"
              "    return float4(i.position + n + float3(i.uv1, 0) + i.c.xyz, 1.0); }\n"
              "[shader(\"fragment\")] float4 fsMain() : SV_Target { return 1; }\n");
        write(dir / "mixed.shader", R"({ "renderer": "wgpu", "name": "mixed", "slang": "mixed.slang" })");
        assetlib::CookContext ctx;
        ctx.sourcePath = dir / "mixed.shader";
        ctx.outputPath = dir / "mixed.cshader";
        const assetlib::CookResult r = cooker.cook(ctx);
        CHECK(r.success, "a shader with struct and loose vertex inputs cooks (%s)", r.error.c_str());
        assetlib::ShaderAsset sh;
        const bool loaded = r.success && assetlib::loadShader(sh, ctx.outputPath);
        CHECK(loaded && sh.vertexInputs.size() == 4, "four vertex inputs recorded");
        std::string wgsl;
        if (loaded) wgsl = slice(sh, sh.variants[0].vsOffset, sh.variants[0].vsSize);
        bool allMatch = loaded && sh.vertexInputs.size() == 4;
        const struct { uint32_t flag; const char* ident; } want[] = {
            {assetlib::VF_POSITION, "position_"}, {assetlib::VF_UV1, "uv1_"},
            {assetlib::VF_COLOR, "c_"}, {assetlib::VF_NORMAL, "n_"}};
        for (const auto& w : want) {
            const assetlib::ShaderVertexInput* in = nullptr;
            for (const auto& v : sh.vertexInputs) if (v.attribute == w.flag) in = &v;
            const std::string decl = "@location(" + (in ? std::to_string(in->location) : "?") + ") "
                                   + w.ident;
            if (!in || wgsl.find(decl) == std::string::npos) {
                std::printf("        %s not at its WGSL location\n", w.ident);
                allMatch = false;
            }
        }
        CHECK(allMatch, "each attribute is at the @location the WGSL gives it");
        if (loaded) {
            // The loader takes no input it cannot lay out: one attribute bit,
            // a location WebGPU has.
            assetlib::ShaderAsset bad = sh, back;
            bad.vertexInputs[0].attribute = assetlib::VF_POSITION | assetlib::VF_NORMAL;
            CHECK(assetlib::saveShader(bad, dir / "bad_in.cshader")
                  && !assetlib::loadShader(back, dir / "bad_in.cshader"),
                  "an input naming two attributes does not load");
            bad = sh;
            bad.vertexInputs[0].location = 16;
            CHECK(assetlib::saveShader(bad, dir / "bad_loc.cshader")
                  && !assetlib::loadShader(back, dir / "bad_loc.cshader"),
                  "an input at location 16 does not load");
        }

        write(dir / "odd.slang",
              "[shader(\"vertex\")] float4 vsMain(float3 p : POSITION, float4 x : FANCY) : SV_Position {\n"
              "    return float4(p + x.xyz, 1.0); }\n"
              "[shader(\"fragment\")] float4 fsMain() : SV_Target { return 1; }\n");
        write(dir / "odd.shader", R"({ "renderer": "wgpu", "name": "odd", "slang": "odd.slang" })");
        ctx.sourcePath = dir / "odd.shader";
        ctx.outputPath = dir / "odd.cshader";
        const assetlib::CookResult r2 = cooker.cook(ctx);
        CHECK(!r2.success && r2.error.find("FANCY") != std::string::npos,
              "a vertex input no cooked attribute is refused by its semantic: %s", r2.error.c_str());

        write(dir / "grow.slang",
              "struct VsIn { float3 p : POSITION;\n#ifdef EXTRA\n float3 n : NORMAL;\n#endif\n };\n"
              "[shader(\"vertex\")] float4 vsMain(VsIn i) : SV_Position {\n"
              "#ifdef EXTRA\n return float4(i.p + i.n, 1.0);\n#else\n return float4(i.p, 1.0);\n#endif\n }\n"
              "[shader(\"fragment\")] float4 fsMain() : SV_Target { return 1; }\n");
        write(dir / "grow.shader", R"({ "renderer": "wgpu", "name": "grow", "slang": "grow.slang",
                                       "features": [ { "name": "EXTRA" } ] })");
        ctx.sourcePath = dir / "grow.shader";
        ctx.outputPath = dir / "grow.cshader";
        const assetlib::CookResult r3 = cooker.cook(ctx);
        CHECK(!r3.success && r3.error.find("vertex inputs") != std::string::npos,
              "a feature that adds a vertex input is refused: %s", r3.error.c_str());
    }

    // ── failures, by name ───────────────────────────────────────────────────
    {
        write(dir / "broken.slang", "[shader(\"vertex\")] float4 vsMain() : SV_Position { return undefinedThing; }\n"
                                    "[shader(\"fragment\")] float4 fsMain() : SV_Target { return 1; }\n");
        write(dir / "broken.shader", R"({ "renderer": "wgpu", "name": "broken", "slang": "broken.slang" })");
        assetlib::CookContext ctx;
        ctx.sourcePath = dir / "broken.shader";
        ctx.outputPath = dir / "broken.cshader";
        const assetlib::CookResult r = cooker.cook(ctx);
        CHECK(!r.success && r.error.find("broken") != std::string::npos
              && r.error.find("undefinedThing") != std::string::npos,
              "a Slang error fails the cook with slangc's message");
    }
    {
        shadercook::ShaderManifest m;
        const auto r = shadercook::parseShaderManifest(
            R"({ "renderer": "wgpu", "name": "p", "slang": "p.slang", "parameters": [] })", dir, m);
        CHECK(!r.ok && r.error.find("parameters") != std::string::npos,
              "parameters on a wgpu shader are refused: %s", r.error.c_str());
        const auto r2 = shadercook::parseShaderManifest(
            R"({ "renderer": "wgpu", "name": "p", "slang": "p.slang", "vertex": "vs.slang" })", dir, m);
        CHECK(!r2.ok, "\"slang\" beside \"vertex\" is refused: %s", r2.error.c_str());
        const auto r3 = shadercook::parseShaderManifest(
            R"({ "renderer": "wgpu", "name": "p", "slang": "p.slang",
                 "samplers": [ { "name": "baseColor", "uniform": "s_baseColor", "stage": 0 } ] })",
            dir, m);
        CHECK(!r3.ok && r3.error.find("bgfx") != std::string::npos,
              "bgfx's uniform and stage on a wgpu sampler are refused: %s", r3.error.c_str());
    }

    // ── librhi's, a metallib (WO-090) ──────────────────────────────────────
    // On a Mac: the profile is Apple's Metal compiler's. Elsewhere librhi has
    // no profile to cook, and the cook says so by name.
    {
        const auto rhi = ShaderCooker::profilesFor("librhi");
#if defined(__APPLE__)
        CHECK(rhi.size() == 1 && rhi[0] == assetlib::kProfileMetallib,
              "librhi's profile here is metallib alone");
#else
        CHECK(rhi.empty(), "librhi has no profile off a Mac");
#endif
        auto cookRhi = [&](const std::string& name, const std::string& slang, assetlib::ShaderAsset& sh) {
            write(dir / (name + ".slang"), slang);
            write(dir / (name + ".shader"), R"({ "renderer": "librhi", "name": ")" + name
                                                + R"(", "slang": ")" + name + R"(.slang" })");
            assetlib::CookContext ctx;
            ctx.sourcePath = dir / (name + ".shader");
            ctx.outputPath = dir / (name + ".cshader");
            const assetlib::CookResult r = cooker.cook(ctx);
            if (r.success) assetlib::loadShader(sh, ctx.outputPath);
            return r;
        };
#if defined(__APPLE__) && ENGINE_TEST_LIBRHI_MODULES
        // The engine's triangle, and one through librhi's own modules. Only
        // where librhi is checked out: its shaders/ is the include path every
        // librhi shader resolves on (a CI job without the private repository).
        assetlib::ShaderAsset tri;
        {
            std::ifstream f(fs::path(ENGINE_SOURCE_DIR) / "shaders" / "triangle.slang");
            const std::string src((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
            const assetlib::CookResult r = cookRhi("rhitri", src, tri);
            CHECK(r.success && tri.renderer == "librhi" && tri.variants.size() == 1
                      && tri.variants[0].profile == assetlib::kProfileMetallib,
                  "shaders/triangle.slang cooks for librhi: one metallib variant (%s)", r.error.c_str());
            if (!tri.variants.empty()) {
                const auto& v = tri.variants[0];
                const std::string vs = slice(tri, v.vsOffset, v.vsSize), fsl = slice(tri, v.fsOffset, v.fsSize);
                CHECK(vs.rfind("MTLB", 0) == 0 && fsl.rfind("MTLB", 0) == 0,
                      "both slices are metallibs");
                CHECK(vs.find("vsMain") != std::string::npos && vs.find("fsMain") == std::string::npos
                          && fsl.find("fsMain") != std::string::npos && fsl.find("vsMain") == std::string::npos,
                      "each slice holds its own entry point and not the other's");
            }
        }
        {
            assetlib::ShaderAsset sh;
            const assetlib::CookResult r = cookRhi("bindless",
                "import rhi.indirect;\nimport rhi.bindless;\n"
                "struct P { uint tex; uint smp; };\n"
                "struct VsOut { float4 position : SV_Position; float2 uv : TEXCOORD0; };\n"
                "[shader(\"vertex\")] VsOut vsMain(uint i : SV_VertexID) {\n"
                "    uint v = rhi_vertexIndex(i); VsOut o; o.uv = float2(v & 1, v >> 1);\n"
                "    o.position = float4(o.uv, 0.0, 1.0); return o;\n}\n"
                "[shader(\"fragment\")] float4 fsMain(VsOut v) : SV_Target {\n"
                "    let p = rhi_userConstants<P>();\n"
                "    return rhi_texture(p.tex).Sample(rhi_sampler(p.smp), v.uv);\n}\n", sh);
            CHECK(r.success, "a shader through rhi.bindless and rhi.indirect cooks: librhi's "
                  "globals are its own (%s)", r.error.c_str());
            assetlib::CookContext ctx;
            ctx.sourcePath = dir / "bindless.shader";
            bool declared = false;
            for (const auto& p : cooker.declaredInputs(ctx))
                if (p.filename() == "bindless.slang" && p.parent_path().filename() == "rhi") declared = true;
            CHECK(declared, "librhi's rhi/bindless.slang is a declared input: editing it re-keys the cook");
            CHECK(cooker.settingsFingerprint(ctx).value.find("metallib") != std::string::npos,
                  "the key names the metallib profile");
        }
        // A material's textures through librhi.material: declared ones cook,
        // an undeclared one fails, naming it.
        {
            const std::string body =
                "import librhi.material;\n"
                "struct VsOut { float4 position : SV_Position; float2 uv : TEXCOORD0; };\n"
                "[shader(\"vertex\")] VsOut vsMain(uint i : SV_VertexID) {\n"
                "    VsOut o; o.position = float4(float(i), 0.0, 0.0, 1.0); o.uv = float2(0.5); return o;\n}\n"
                "[shader(\"fragment\")] float4 fsMain(VsOut v) : SV_Target {\n"
                "    return materialTexture(MATERIAL_baseColor).Sample(materialSampler(), v.uv);\n}\n";
            write(dir / "mat.slang", body);
            write(dir / "mat.shader", R"({ "renderer": "librhi", "name": "mat", "slang": "mat.slang",
                "samplers": [ { "name": "normalMap" }, { "name": "baseColor", "fallback": "white" } ] })");
            assetlib::CookContext ctx;
            ctx.sourcePath = dir / "mat.shader";
            ctx.outputPath = dir / "mat.cshader";
            assetlib::CookResult r = cooker.cook(ctx);
            assetlib::ShaderAsset sh;
            CHECK(r.success && assetlib::loadShader(sh, ctx.outputPath) && sh.samplers.size() == 2
                      && sh.samplers[1].name == "baseColor" && sh.samplers[1].stage == 1
                      && sh.samplers[1].fallback == "white",
                  "a librhi shader's declared textures cook, each keeping its slot and fallback (%s)",
                  r.error.c_str());
            bool moduleDeclared = false;
            for (const auto& p : cooker.declaredInputs(ctx))
                if (p.filename() == "material.slang" && p.parent_path().filename() == "librhi") moduleDeclared = true;
            CHECK(moduleDeclared, "shaders/librhi/material.slang is a declared input");
            write(dir / "mat.shader", R"({ "renderer": "librhi", "name": "mat", "slang": "mat.slang",
                "samplers": [ { "name": "normalMap" } ] })");
            r = cooker.cook(ctx);
            CHECK(!r.success && r.error.find("MATERIAL_baseColor") != std::string::npos,
                  "a texture the .shader does not declare fails the cook, naming it");
        }
        {
            assetlib::ShaderAsset sh;
            const assetlib::CookResult r = cookRhi("ownbinding",
                "Texture2D baseColor;\nSamplerState s;\n"
                "struct VsOut { float4 position : SV_Position; };\n"
                "[shader(\"vertex\")] VsOut vsMain(uint i : SV_VertexID) {\n"
                "    VsOut o; o.position = float4(float(i), 0.0, 0.0, 1.0); return o;\n}\n"
                "[shader(\"fragment\")] float4 fsMain(VsOut v) : SV_Target {\n"
                "    return baseColor.Sample(s, float2(0.5));\n}\n", sh);
            CHECK(!r.success && r.error.find("\"baseColor\"") != std::string::npos
                      && r.error.find("bindless") != std::string::npos,
                  "a librhi shader binding a texture of its own is refused by name: %s", r.error.c_str());
        }
        {
            assetlib::ShaderAsset sh;
            const assetlib::CookResult r = cookRhi("vertexin",
                "struct VsOut { float4 position : SV_Position; };\n"
                "[shader(\"vertex\")] VsOut vsMain(float3 pos : POSITION) {\n"
                "    VsOut o; o.position = float4(pos, 1.0); return o;\n}\n"
                "[shader(\"fragment\")] float4 fsMain(VsOut v) : SV_Target { return float4(1.0); }\n", sh);
            CHECK(!r.success && r.error.find("POSITION") != std::string::npos
                      && r.error.find("vertex buffers") != std::string::npos,
                  "a librhi shader reading a vertex input is refused by name: %s", r.error.c_str());
        }
#else
        // Off a Mac, or without librhi checked out: refused, naming librhi.
        assetlib::ShaderAsset sh;
        const assetlib::CookResult r = cookRhi("rhitri", "// unused\n", sh);
        CHECK(!r.success && r.error.find("librhi") != std::string::npos,
              "a librhi shader without librhi's shaders fails, naming librhi: %s", r.error.c_str());
#endif
    }

    fs::remove_all(dir, ec);
    if (g_failures) {
        std::printf("slang_shader_cook_test: FAIL — %d failure(s)\n", g_failures);
        return 1;
    }
    std::printf("slang_shader_cook_test: PASS\n");
    return 0;
}
