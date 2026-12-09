#pragma once
// ── slangc invocation — one Slang entry point to WGSL, one child process ────
//
// ONE concern: run Slang's compiler for a single (source, entry point, stage,
// defines) and hand back the WGSL or slangc's diagnostics. The Slang half of
// what shaderc_invoke is for bgfx's `.sc` (DR-0013, WO-146), out of process for
// the same reason: a crash in the compiler stays out of the editor.
#include <filesystem>
#include <string>
#include <vector>

#include "assets/cookers/shader/shaderc_invoke.h"   // CompileResult, ShaderStage

namespace shadercook {

struct SlangRequest {
    std::filesystem::path source;
    std::string entry;                        // "vsMain"
    ShaderStage stage = ShaderStage::Vertex;
    std::vector<std::filesystem::path> includeDirs;   // -I: `import` and `#include`
    std::vector<std::string> defines;         // feature defines for this variant
};

// Absolute path to slangc. Resolution order:
//   1. $ENGINE_SLANGC       — override
//   2. ENGINE_SLANGC_PATH   — baked in by CMake (cmake/EngineSlang.cmake), which
//                             found and version-checked the pinned release
// Empty when neither resolves to an existing file.
std::filesystem::path findSlangc();

// What `slangc -v` says ("2026.19"), asked once per path; empty when it cannot
// run. It keys the cook: two versions may emit different code from one source.
std::string slangcVersion(const std::filesystem::path& slangcExe);

// WGSL text in `bytecode`, the entry point keeping its name; Slang's
// reflection (JSON) in `reflection`.
CompileResult compileSlangToWgsl(const std::filesystem::path& slangcExe,
                                 const SlangRequest& req);

} // namespace shadercook
