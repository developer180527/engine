#include "render/shader/shader_library.h"
#include "core/content/content_mount.h"
#include "core/logger.h"

namespace fs = std::filesystem;

ShaderLibrary::ShaderLibrary()
    : m_programs([](const bgfx::ProgramHandle& h) {
          // Destroying a program also releases the two shaders it was built
          // from — bgfx refcounts them, and createProgram(..., true) transferred
          // ownership at creation.
          if (bgfx::isValid(h)) bgfx::destroy(h);
      }) {}

ShaderLibrary::~ShaderLibrary() { shutdown(); }

namespace { rshader::RendererKind g_rendererOverride = rshader::RendererKind::Other; }

void ShaderLibrary::overrideRendererForTest(rshader::RendererKind kind) {
    g_rendererOverride = kind;
}

rshader::RendererKind ShaderLibrary::currentRenderer() {
    if (g_rendererOverride != rshader::RendererKind::Other) return g_rendererOverride;
    switch (bgfx::getRendererType()) {
        case bgfx::RendererType::Metal:      return rshader::RendererKind::Metal;
        case bgfx::RendererType::Vulkan:     return rshader::RendererKind::Vulkan;
        case bgfx::RendererType::Direct3D11: return rshader::RendererKind::Direct3D11;
        case bgfx::RendererType::Direct3D12: return rshader::RendererKind::Direct3D12;
        case bgfx::RendererType::OpenGL:
        case bgfx::RendererType::OpenGLES:   return rshader::RendererKind::OpenGL;
        default:                             return rshader::RendererKind::Other;
    }
}

void ShaderLibrary::setSearchRoot(const fs::path& cacheRoot) {
    if (m_searchRoot == cacheRoot) return;
    m_searchRoot = cacheRoot;
    m_byName.clear();
    m_indexed = false;
}

void ShaderLibrary::buildIndex() {
    if (m_indexed) return;
    m_indexed = true;
    if (m_searchRoot.empty()) return;

    const fs::path dir = m_searchRoot / "shaders";
    // Through the mount (WO-128): a shipped game's shaders are in its packs.
    for (const fs::path& file : content::mount().list(dir)) {
        // Read the header to learn the shader's own name. Cheap: the parse
        // stops caring after the interface, and there are a handful of files.
        assetlib::ShaderAsset sh;
        if (!assetlib::loadShader(sh, file) || sh.name.empty()) continue;
        // bgfx's library: a shader cooked for another renderer is not a
        // candidate, so a wgpu "standard" beside bgfx's never shadows it (G3).
        if (sh.renderer != "bgfx") continue;
        // First writer wins, deterministically by filename, so a stale
        // duplicate from an older cook can't shadow the current one at random.
        auto it = m_byName.find(sh.name);
        if (it == m_byName.end() || file.filename() < it->second.filename())
            m_byName[sh.name] = file;
    }
    LOG_INFO("ShaderLibrary", "indexed %zu cooked shader(s) under %s",
             m_byName.size(), dir.string().c_str());
}

fs::path ShaderLibrary::resolveByName(const std::string& name) {
    buildIndex();
    const auto it = m_byName.find(name);
    return it == m_byName.end() ? fs::path{} : it->second;
}

const assetlib::ShaderAsset* ShaderLibrary::load(const fs::path& cookedPath) {
    const std::string key = cookedPath.string();
    if (const auto it = m_assets.find(key); it != m_assets.end())
        return &it->second;

    assetlib::ShaderAsset sh;
    if (!assetlib::loadShader(sh, cookedPath)) {
        if (!m_reported[key]) {
            m_reported[key] = true;
            LOG_ERROR("ShaderLibrary", "cannot load cooked shader %s", key.c_str());
        }
        return nullptr;
    }
    LOG_INFO("ShaderLibrary", "loaded %s: %zu variant(s), %zu param(s), "
             "%zu sampler(s)", sh.name.c_str(), sh.variants.size(),
             sh.params.size(), sh.samplers.size());
    return &m_assets.emplace(key, std::move(sh)).first->second;
}

const assetlib::ShaderAsset* ShaderLibrary::interfaceOf(const fs::path& cookedPath) {
    return load(cookedPath);
}

bgfx::ProgramHandle ShaderLibrary::program(const fs::path& cookedPath,
                                           uint32_t featureMask) {
    const assetlib::ShaderAsset* sh = load(cookedPath);
    if (!sh) return BGFX_INVALID_HANDLE;

    const auto choice = rshader::selectVariant(*sh, featureMask, currentRenderer());
    if (!choice.ok()) {
        const std::string k = cookedPath.string() + "#sel";
        if (!m_reported[k]) {
            m_reported[k] = true;
            LOG_ERROR("ShaderLibrary", "%s", choice.error.c_str());
        }
        return BGFX_INVALID_HANDLE;
    }

    uint32_t profile = 0;
    rshader::profileForRenderer(currentRenderer(), profile);
    const std::string key = rshader::programKey(cookedPath.string(), featureMask,
                                                profile);

    bgfx::ProgramHandle prog = BGFX_INVALID_HANDLE;
    const bool ok = m_programs.acquire(
        key, sh->name + " [" + assetlib::profileName(profile) + "]",
        [&](bgfx::ProgramHandle& out, size_t& bytes) {
            const assetlib::ShaderVariant& v = *choice.variant;
            // bgfx::copy, not makeRef: makeRef requires the bytes to outlive
            // the frame, and m_assets is free to be evicted or the blob moved.
            const bgfx::Memory* vsm = bgfx::copy(sh->blob.data() + v.vsOffset,
                                                 v.vsSize);
            const bgfx::Memory* fsm = bgfx::copy(sh->blob.data() + v.fsOffset,
                                                 v.fsSize);
            bgfx::ShaderHandle vs = bgfx::createShader(vsm);
            bgfx::ShaderHandle fs = bgfx::createShader(fsm);
            if (!bgfx::isValid(vs) || !bgfx::isValid(fs)) {
                // Leaving a valid half behind would leak it for the process
                // lifetime — createProgram never runs to take ownership.
                if (bgfx::isValid(vs)) bgfx::destroy(vs);
                if (bgfx::isValid(fs)) bgfx::destroy(fs);
                return false;
            }
            out   = bgfx::createProgram(vs, fs, /*destroyShaders*/ true);
            bytes = v.vsSize + v.fsSize;
            return bgfx::isValid(out);
        },
        prog);

    if (!ok) {
        const std::string k = cookedPath.string() + "#prog";
        if (!m_reported[k]) {
            m_reported[k] = true;
            LOG_ERROR("ShaderLibrary", "failed to create program for %s "
                      "(mask 0x%x, %s)", sh->name.c_str(), featureMask,
                      assetlib::profileName(profile));
        }
        return BGFX_INVALID_HANDLE;
    }
    return prog;
}

std::string ShaderLibrary::keyFor(const fs::path& cookedPath,
                                  uint32_t featureMask) const {
    uint32_t profile = 0;
    if (!rshader::profileForRenderer(currentRenderer(), profile)) return {};
    return rshader::programKey(cookedPath.string(), featureMask, profile);
}

bool ShaderLibrary::releaseProgram(const fs::path& cookedPath, uint32_t featureMask) {
    const std::string key = keyFor(cookedPath, featureMask);
    return !key.empty() && m_programs.release(key);
}

uint32_t ShaderLibrary::programRefs(const fs::path& cookedPath,
                                    uint32_t featureMask) const {
    const std::string key = keyFor(cookedPath, featureMask);
    return key.empty() ? 0u : m_programs.refCount(key);
}

bgfx::UniformHandle ShaderLibrary::uniform(const std::string& name,
                                           bgfx::UniformType::Enum type,
                                           uint16_t num) {
    if (const auto it = m_uniforms.find(name); it != m_uniforms.end())
        return it->second;
    const bgfx::UniformHandle h = bgfx::createUniform(name.c_str(), type, num);
    m_uniforms.emplace(name, h);
    return h;
}

void ShaderLibrary::shutdown() {
    // Unreferenced entries first — the cache's destroyer does the bgfx::destroy
    // for those, so doing it by hand as well would be a double-destroy.
    m_programs.evictAllUnreferenced();

    // Whatever survives is still referenced, which at shutdown means a pipeline
    // forgot to release rather than that the program is in use. The cache
    // deliberately refuses to evict referenced entries (that would be a
    // use-after-free mid-frame), so drop the leaked references, say so, and
    // let the cache destroy them.
    //
    // This used to bgfx::destroy the handle directly and leave the entry in the
    // cache, so the destructor's second shutdown() found it again and destroyed
    // the same handle twice (WO-063).
    for (const auto& r : m_programs.stillReferenced()) {
        LOG_WARN("ShaderLibrary", "program still referenced at shutdown: %s "
                 "(refs %u)", r.owner.c_str(), r.refs);
        while (m_programs.release(r.key)) {}
    }
    m_programs.evictAllUnreferenced();
    for (auto& [name, h] : m_uniforms)
        if (bgfx::isValid(h)) bgfx::destroy(h);
    m_uniforms.clear();
    m_assets.clear();
    m_reported.clear();
}
