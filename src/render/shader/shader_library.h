#pragma once
// ── ShaderLibrary — cooked .cshader in, bgfx programs out ───────────────────
//
// ONE concern: hand out the program (and the uniform handles) for a cooked
// shader variant, creating each at most once.
//
// This is what lets a project ship its own shading. `ForwardPipeline` currently
// #includes compiled-in byte arrays, so the only shaders that can ever run are
// the ones the engine was built with — the concrete reason `IRenderPipeline`
// isn't a usable customization point (docs/plans/renderer-audit-and-plan.md R3).
//
// Programs are content-keyed through GpuResourceCache, the same machinery the
// textures use: two materials on the same variant share one program, refcounted
// and reported in the VRAM census rather than leaked into an untracked map.
//
// The decision-making half lives in shader_select.h and is GPU-free, so variant
// selection has tests. What remains here is bgfx calls, which do not.
#include "render/gpu_resource_cache.h"
#include "render/shader/shader_select.h"

#include <assetlib/shader_asset.h>
#include <bgfx/bgfx.h>

#include <filesystem>
#include <string>
#include <unordered_map>

class ShaderLibrary {
public:
    ShaderLibrary();
    ~ShaderLibrary();

    ShaderLibrary(const ShaderLibrary&)            = delete;
    ShaderLibrary& operator=(const ShaderLibrary&) = delete;

    // ── Resolution by NAME, not by registry ─────────────────────────────────
    // A shipped dist has no registry.db (engine_player sets
    // openAssetDatabase=false) — everything resolves by paths baked into cooked
    // content. Shaders need the same property, so the library indexes
    // <root>/shaders/*.cooked by the name each .cshader carries inside itself.
    // Identical in dev and dist, no manifest to keep in sync, and the index is
    // cheap precisely because the closed-feature rule keeps shader counts small.
    void setSearchRoot(const std::filesystem::path& cacheRoot);
    // Cooked path for a shader by its declared name ("standard"), or empty.
    std::filesystem::path resolveByName(const std::string& name);

    // Load (or reuse) a cooked shader and return the program for `featureMask`
    // on the live renderer. Returns an invalid handle on any failure, having
    // logged WHY — a renderer with no program draws nothing, and "nothing
    // rendered" with no message is the worst outcome in this whole subsystem.
    //
    // EVERY call takes a reference, so every call needs a matching
    // releaseProgram(). A caller that looks the program up per draw must hold
    // it once and reuse the handle, not call this per draw (WO-063).
    bgfx::ProgramHandle program(const std::filesystem::path& cookedPath,
                                uint32_t featureMask);

    // Give back one reference taken by program(). The program stays resident
    // (eviction is the cache's decision); this only stops it being reported as
    // still referenced at shutdown. False when nothing was held for that
    // variant — a double release, worth a test failing on.
    bool releaseProgram(const std::filesystem::path& cookedPath,
                        uint32_t featureMask);

    // References held on one variant on the live renderer, and on all of them.
    // For tests and the shutdown report.
    uint32_t programRefs(const std::filesystem::path& cookedPath,
                         uint32_t featureMask) const;
    size_t   referencedPrograms() const { return m_programs.stillReferenced().size(); }

    // The cooked interface, for a material to bind against. Null when the
    // shader could not be loaded.
    const assetlib::ShaderAsset* interfaceOf(const std::filesystem::path& cookedPath);

    // Uniform handle by name, created once and shared. bgfx refcounts uniforms
    // internally, but it hands back a NEW handle each createUniform() call —
    // destroying one then destroys a uniform another material still uses, so
    // the dedup has to happen here.
    bgfx::UniformHandle uniform(const std::string& name,
                                bgfx::UniformType::Enum type, uint16_t num = 1);

    // Release every program and uniform. Called on renderer shutdown; safe to
    // call twice.
    void shutdown();

    gpucache::CacheStats stats() const { return m_programs.stats(); }

    // The live renderer as shader_select sees it. Exposed for diagnostics and
    // for the "cooked for the wrong backend" message.
    static rshader::RendererKind currentRenderer();

    // Tests only: answer currentRenderer() with `kind` instead of asking bgfx.
    // The headless test device is bgfx's Noop backend, which maps to Other and
    // so selects no variant at all — without this, no test can obtain a cooked
    // program and the reference counting above is untestable. Noop accepts any
    // well-formed bgfx shader binary, so a SPIR-V variant creates fine on it.
    // Pass Other to clear.
    static void overrideRendererForTest(rshader::RendererKind kind);

private:
    // Cached parse of a .cshader. Keyed by path: the bytecode blob is the bulk
    // of it and is only needed while creating programs, but the declared
    // interface is read per draw-setup, so it stays.
    std::unordered_map<std::string, assetlib::ShaderAsset> m_assets;

    gpucache::GpuResourceCache<bgfx::ProgramHandle> m_programs;
    std::unordered_map<std::string, bgfx::UniformHandle> m_uniforms;

    // Paths already reported as broken. Without this a shader that fails to
    // load logs once per draw, per frame — which buries the message it was
    // trying to deliver.
    std::unordered_map<std::string, bool> m_reported;

    const assetlib::ShaderAsset* load(const std::filesystem::path& cookedPath);

    std::filesystem::path m_searchRoot;
    std::unordered_map<std::string, std::filesystem::path> m_byName;
    bool m_indexed = false;
    void buildIndex();

    // The cache key program() used for this variant, or empty when no profile
    // applies to the live renderer.
    std::string keyFor(const std::filesystem::path& cookedPath,
                       uint32_t featureMask) const;
};
