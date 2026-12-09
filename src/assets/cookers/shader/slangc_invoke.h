#pragma once
// ── slangc invocation — one Slang entry point, one child process ────────────
//
// ONE concern: run Slang's compiler (DR-0013) for a single (source, entry
// point, stage, defines, target) and hand back the code or slangc's
// diagnostics. Out of process: slangc is a third-party compiler stack, and a
// crash in it stays out of the editor.
#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace shadercook {

enum class ShaderStage { Vertex, Fragment };

// What a compile is for.
//   Wgsl:      the wgpu renderer's (WO-146), with Slang's reflection.
//   BgfxSpirv: the SPIR-V bgfx's container is made from (WO-147), the same
//              flags as cmake/EngineSlang.cmake's build step, which say why.
//   Dxbc:      D3D's bytecode for that container (Windows only).
//   Metallib:  the librhi renderer's on Apple (WO-090), with Slang's
//              reflection; librhi's shaders/ on the include path.
enum class SlangTarget { Wgsl, BgfxSpirv, Dxbc, Metallib };

struct SlangRequest {
    std::filesystem::path source;
    std::string entry;                        // "vsMain"
    ShaderStage stage = ShaderStage::Vertex;
    std::vector<std::filesystem::path> includeDirs;   // -I: `import` and `#include`
    std::vector<std::string> defines;         // feature defines for this variant
};

struct CompileResult {
    bool ok = false;
    std::vector<uint8_t> bytecode;
    std::string diagnostics;   // slangc's stdout+stderr, verbatim
    std::string error;         // our own failure (spawn, missing tool, ...)
    std::string reflection;    // Wgsl and Metallib: slangc's -reflection-json, verbatim
};

// Absolute path to slangc. Resolution order:
//   1. $ENGINE_SLANGC       — override
//   2. ENGINE_SLANGC_PATH   — baked in by CMake (cmake/EngineSlang.cmake), which
//                             fetched and version-checked the pinned release
// Empty when neither resolves to an existing file.
std::filesystem::path findSlangc();

// What `slangc -v` says ("2026.19"), asked once per path; empty when it cannot
// run. It keys the cook: two versions may emit different code from one source.
std::string slangcVersion(const std::filesystem::path& slangcExe);

// The Metal compiler slangc runs for a metallib (`xcrun metal`): the first
// line of its --version ("Apple metal version 32023.922 (...)"), asked once;
// empty when it cannot run. It keys the librhi profile's cook: an Xcode or
// Metal toolchain update may emit other code from one source.
std::string metalCompilerVersion();

// The code for `target` (WGSL text, SPIR-V words or DXBC), the entry point
// keeping its name in WGSL.
CompileResult compileSlang(const std::filesystem::path& slangcExe, const SlangRequest& req,
                           SlangTarget target);

} // namespace shadercook
