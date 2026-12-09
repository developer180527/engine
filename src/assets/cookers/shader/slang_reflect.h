#pragma once
// ── Slang reflection — the resources a Slang shader binds ──────────────────
//
// ONE concern: read slangc's -reflection-json into the bindings a cooked wgpu
// shader carries (assetlib::ShaderBinding), so the renderer lays out its bind
// group from the shader, and the cooker can check a declared sampler against
// a texture the shader really has. Parses compiler output, not authored input,
// but strictly: anything it does not understand fails by name.
#include <string>
#include <utility>
#include <vector>

#include <assetlib/shader_asset.h>

namespace shadercook {

// Every global parameter as a binding: Texture2D, SamplerState, or "other"
// (named, so the renderer can refuse it by name). False with `error` when the
// JSON is not what slangc writes.
bool readSlangBindings(const std::string& reflectionJson,
                       std::vector<assetlib::ShaderBinding>& out, std::string& error);

// The vertex entry's inputs as cooked attributes at WGSL locations. The
// semantic of each input comes from the reflection; its location from the
// WGSL slangc wrote, because Slang's reflected varying indices do not always
// match the @location it emits (2026.19: a struct input beside a loose one).
// An input with no cooked attribute (a semantic the mesh format has no bit
// for), two inputs of one name or one attribute, or an input the WGSL does not
// place fails by name. A non-vertex entry has none.
// The vertex entry's varying inputs, (name, semantic), through struct fields;
// none for another stage (a system value such as SV_VertexID is not one).
// What a librhi shader may not have (WO-090: no vertex buffers).
bool readSlangVertexInputNames(const std::string& reflectionJson, const std::string& entry,
                               std::vector<std::pair<std::string, std::string>>& out,
                               std::string& error);

bool readSlangVertexInputs(const std::string& reflectionJson, const std::string& wgsl,
                           const std::string& entry,
                           std::vector<assetlib::ShaderVertexInput>& out, std::string& error);

} // namespace shadercook
