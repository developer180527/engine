#pragma once
// ── .shader manifest — the authored source format ───────────────────────────
//
// ONE concern: parse and validate a `.shader` file into a structure the cooker
// can act on. No compiling, no file writing, no slangc.
//
// A `.shader` is JSON next to the Slang sources it names (DR-0013), cooked
// for one renderer, which it names:
//
//   {
//     "name":     "standard",
//     "renderer": "bgfx",
//     "vertex":   "bgfx/vs_triangle.slang",
//     "fragment": "bgfx/fs_triangle.slang",
//     "features": [ { "name": "SKINNED", "define": "SKINNED" } ],
//     "parameters": [
//       { "name": "roughness", "type": "float", "uniform": "u_params",
//         "offset": 1, "default": 0.7 }
//     ],
//     "samplers": [
//       { "name": "baseColor", "uniform": "s_baseColor", "stage": 0,
//         "fallback": "white" }
//     ]
//   }
//
// "vertex" and "fragment" are one source each, whose entry points default to
// `main`; or "slang" names one source holding both, whose entry points
// default to vsMain and fsMain. "vertexEntry" and "fragmentEntry" name others.
//
// The renderer decides the rest. A bgfx source follows bgfx's conventions
// (bgfx_container.h: one cbuffer UniformBlock, `<name>Texture` and
// `<name>Sampler`, bgfx's attribute names) and is cooked to bgfx's container
// for metal, spirv and dxbc (WO-147); its parameters pack into its uniforms
// and its samplers name a uniform and a stage, all checked against the
// compiled tables. A wgpu source is cooked to WGSL (WO-146); a sampler is a
// name, the shader's `Texture2D baseColor`, and a fallback, its binding the
// shader's (Slang's reflection), and it declares no parameters yet. A librhi
// source is cooked to a metallib (WO-090), librhi's shaders/ on its include
// path; it binds nothing of its own (a resource is reached by bindless index
// through rhi.bindless) and declares no parameters yet. Its samplers are a
// name and a fallback, as wgpu's; each is a slot among the material's
// bindless texture indices, in declaration order (its `stage`), which the
// shader reads as `materialTexture(MATERIAL_<name>)` (shaders/librhi/
// material.slang; the cook defines MATERIAL_<name> to the slot). Its
// "vertexInputs" list the cooked attributes it reads by semantic ("POSITION",
// "NORMAL", ...); the cook defines MESH_<semantic> for each, which is what
// makes librhi.mesh's reader for it exist (shaders/librhi/mesh.slang).
//
// `features` is a CLOSED list of preprocessor defines. That is the whole
// anti-bloat policy: a material selects a combination, it cannot invent one.
// The full matrix is 2^features per profile, which stays cookable precisely
// because the list is short and the engine owns it.
//
// Parsing is separated from cooking because it is the part that reads
// untrusted input — a `.shader` can come from a project, not just the engine —
// and because it is the part worth testing without a compiler on the machine.
#include <assetlib/shader_asset.h>

#include <filesystem>
#include <string>
#include <vector>

namespace shadercook {

// A librhi shader's textures, at most: the material's bindless indices are
// root constants (user words 0..7, the sampler's index word 8;
// shaders/librhi/material.slang reads them).
constexpr uint32_t kLibrhiMaterialTextures = 8;

struct ManifestFeature {
    std::string name;      // the identity a material selects by
    std::string define;    // what slangc gets (-D); defaults to `name`
};

struct ShaderManifest {
    std::string name;
    std::string renderer;                 // "bgfx", "wgpu" or "librhi" (assetlib::profileRenderer's names)
    std::filesystem::path vertexPath;     // resolved absolute; one file may hold both stages
    std::filesystem::path fragmentPath;
    std::string vsEntry, fsEntry;
    std::vector<ManifestFeature>          features;
    std::vector<assetlib::ShaderParam>    params;
    std::vector<assetlib::ShaderSampler>  samplers;
    // librhi's: the cooked attributes (assetlib::VF_*) the vertex shader
    // reads through librhi.mesh, in the order listed. wgpu's come from
    // Slang's reflection instead; bgfx's from its binaries.
    std::vector<uint32_t>                 vertexAttributes;

    // 1 << features.size() — every feature combination.
    uint32_t variantCount() const { return 1u << features.size(); }
    // The defines active for one mask, in declaration order; for librhi,
    // each sampler's MATERIAL_<name>=<slot> and each vertex input's
    // MESH_<semantic> too.
    std::vector<std::string> definesFor(uint32_t featureMask) const;
};

struct ManifestParseResult {
    bool        ok = false;
    std::string error;      // human-readable, names the offending field
};

// `text` is the raw file; `baseDir` resolves the relative source paths.
//
// Validation is strict and rejects rather than repairing. A `.shader` with a
// typo'd uniform name should fail the cook loudly — the alternative is a
// material parameter that silently writes nowhere, which is invisible in the
// editor and wrong on screen.
ManifestParseResult parseShaderManifest(const std::string& text,
                                        const std::filesystem::path& baseDir,
                                        ShaderManifest& out);

} // namespace shadercook
