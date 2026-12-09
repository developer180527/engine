#pragma once
// ── Slang reflection — the resources a Slang shader binds ──────────────────
//
// ONE concern: read slangc's -reflection-json into the bindings a cooked wgpu
// shader carries (assetlib::ShaderBinding), so the renderer lays out its bind
// group from the shader, and the cooker can check a declared sampler against
// a texture the shader really has. Parses compiler output, not authored input,
// but strictly: anything it does not understand fails by name.
#include <string>
#include <vector>

#include <assetlib/shader_asset.h>

namespace shadercook {

// Every global parameter as a binding: Texture2D, SamplerState, or "other"
// (named, so the renderer can refuse it by name). False with `error` when the
// JSON is not what slangc writes.
bool readSlangBindings(const std::string& reflectionJson,
                       std::vector<assetlib::ShaderBinding>& out, std::string& error);

} // namespace shadercook
