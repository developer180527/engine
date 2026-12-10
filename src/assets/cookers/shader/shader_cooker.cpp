#include "assets/cookers/shader/shader_cooker.h"
#include "assets/cookers/shader/bgfx_container.h"
#include "assets/cookers/shader/shader_manifest.h"
#include "assets/cookers/shader/shader_reflect.h"
#include "assets/cookers/shader/shader_verify.h"
#include "assets/cookers/shader/slang_reflect.h"
#include "assets/cookers/shader/slangc_invoke.h"
#include "core/logger.h"

#include <assetlib/ddc.h>

#include <cstdlib>
#include <cstring>
#include <mutex>
#include <fstream>
#include <algorithm>
#include <set>
#include <sstream>

namespace fs = std::filesystem;
using namespace shadercook;

namespace {

std::string slurp(const fs::path& p) {
    std::ifstream f(p, std::ios::binary);
    if (!f) return {};
    std::ostringstream ss;
    ss << f.rdbuf();
    return ss.str();
}

std::string hex(uint32_t v) {
    char b[16];
    std::snprintf(b, sizeof(b), "%x", v);
    return b;
}

// Hash a stage source AND everything it imports or #includes, transitively.
//
// Hashing only the root source left the same hole one level down: shading
// code factored into a shared module could be edited and nothing would
// re-cook, because the root's bytes were unchanged. Headers are not registry assets either,
// so this is the only place that can see them.
//
// `visited` makes the walk terminate on include cycles and keeps a diamond from
// being hashed twice. The walk is iterative, so no chain is too deep for it:
// it either finds the whole tree or, past kMaxShaderSources files, says so and
// the cook is refused. A key over part of the tree would serve stale bytecode
// when a file past the cut changed (the review of 1d8e52f found the old depth
// limit doing exactly that, silently).
// Collects PATHS; the pipeline hashes them (ICooker::declaredInputs), and
// computeDdcKey sorts them, so the order of the walk does not reach the key.
constexpr size_t kMaxShaderSources = 4096;

// The files one source names, by `#include "..."` and Slang's `import a.b;`,
// found beside it or under an include directory.
std::vector<fs::path> namedBy(const fs::path& file, const std::string& text,
                              const std::vector<fs::path>& includeDirs) {
    std::vector<fs::path> found;
    std::error_code ec;
    auto resolve = [&](const std::string& name) {
        std::vector<fs::path> candidates{ file.parent_path() / name };
        for (const auto& d : includeDirs) candidates.push_back(d / name);
        for (const auto& c : candidates)
            if (fs::exists(c, ec) && fs::is_regular_file(c, ec)) {
                found.push_back(c);
                return;
            }
    };
    // Deliberately a plain scan for `#include "..."`, not a preprocessor: an
    // include inside an #if that is currently false still gets hashed. That
    // over-approximates (an edit to it re-cooks when it needn't have), which is
    // the safe direction — under-approximating serves stale bytecode.
    for (size_t i = 0; (i = text.find("#include", i)) != std::string::npos; ) {
        i += 8;
        const size_t open = text.find('"', i);
        if (open == std::string::npos) continue;
        const size_t nl = text.find('\n', i);
        if (nl != std::string::npos && open > nl) continue;   // <bracket> form
        const size_t close = text.find('"', open + 1);
        if (close == std::string::npos) break;
        const std::string name = text.substr(open + 1, close - open - 1);
        i = close;
        resolve(name);
    }
    // Slang's `import a.b;` at the start of a line reads a/b.slang. Scanned in
    // every file, which can only over-declare.
    for (size_t i = 0; (i = text.find("import", i)) != std::string::npos; ) {
        const size_t at = i;
        i += 6;
        size_t ls = at;
        while (ls > 0 && (text[ls - 1] == ' ' || text[ls - 1] == '\t')) --ls;
        if (ls > 0 && text[ls - 1] != '\n') continue;
        if (i >= text.size() || (text[i] != ' ' && text[i] != '\t')) continue;
        const size_t semi = text.find(';', i);
        const size_t nl = text.find('\n', i);
        if (semi == std::string::npos || (nl != std::string::npos && semi > nl)) continue;
        std::string mod;
        for (size_t k = i; k < semi; ++k) {
            const char c = text[k];
            if (c == ' ' || c == '\t') continue;
            mod += (c == '.') ? '/' : c;
        }
        if (mod.empty() || mod.front() == '"') continue;   // the string form is rare; not followed
        resolve(mod + ".slang");
    }
    return found;
}

// Every source `roots` reach, transitively. False with `why` past
// kMaxShaderSources files: `out` is then part of the tree, never a key.
bool collectSourceTree(const std::vector<fs::path>& roots, const std::vector<fs::path>& includeDirs,
                       std::vector<fs::path>& out, std::string& why) {
    std::set<fs::path> visited;
    std::vector<fs::path> todo(roots.rbegin(), roots.rend());
    while (!todo.empty()) {
        const fs::path file = todo.back();
        todo.pop_back();
        std::error_code ec;
        const fs::path canon = fs::weakly_canonical(file, ec);
        if (!visited.insert(ec ? file : canon).second) continue;
        if (out.size() == kMaxShaderSources) {
            why = "its sources import or include more than " + std::to_string(kMaxShaderSources) +
                  " files; the cook key could not cover them all";
            return false;
        }
        // A file that cannot be read is still DECLARED: the pipeline keys it as
        // "missing", so the key moves when it appears.
        out.push_back(file);
        const std::string text = slurp(file);
        if (text.empty()) continue;
        std::vector<fs::path> next = namedBy(file, text, includeDirs);
        todo.insert(todo.end(), next.rbegin(), next.rend());   // depth first, in the file's order
    }
    return true;
}

// Where a manifest's sources find what they import: beside each stage source,
// then beside the manifest (the engine's shared modules, surface.slang, sit
// beside standard.shader).
// librhi's shaders/ (rhi.bindless, rhi.indirect: how a librhi shader reaches
// its resources), where this build has librhi (WO-090); empty otherwise.
fs::path librhiShaderDir() {
#ifdef ENGINE_LIBRHI_SHADER_DIR
    return fs::path(ENGINE_LIBRHI_SHADER_DIR);
#else
    return {};
#endif
}

// The engine's own shaders/ (librhi.material lives there), as built.
fs::path engineShaderDir() {
#ifdef ENGINE_DEFAULT_ASSETS_DIR
    return fs::path(ENGINE_DEFAULT_ASSETS_DIR);
#else
    return {};
#endif
}

std::vector<fs::path> includeDirsFor(const ShaderManifest& man, const fs::path& manifestDir) {
    std::vector<fs::path> out;
    for (const fs::path& d : { man.vertexPath.parent_path(), man.fragmentPath.parent_path(), manifestDir })
        if (std::find(out.begin(), out.end(), d) == out.end()) out.push_back(d);
    if (man.renderer == "librhi" && !librhiShaderDir().empty()) {
        out.push_back(librhiShaderDir());
        // The engine's shaders/, for librhi.material (the material's textures).
        if (!engineShaderDir().empty()) out.push_back(engineShaderDir());
    }
    return out;
}

std::vector<std::string> splitCsv(const std::string& s) {
    std::vector<std::string> out;
    std::string cur;
    for (char c : s) {
        if (c == ',' || c == ';' || c == ' ') {
            if (!cur.empty()) { out.push_back(cur); cur.clear(); }
        } else {
            cur += c;
        }
    }
    if (!cur.empty()) out.push_back(cur);
    return out;
}

} // namespace

std::vector<uint32_t> ShaderCooker::resolveProfiles(std::string* whyEmpty) {
    std::vector<uint32_t> out;

    if (const char* env = std::getenv("COOK_SHADER_PROFILES")) {
        std::string unknown, uncookable;
        for (const auto& name : splitCsv(env)) {
            uint32_t p = 0;
            if (!assetlib::profileFromName(name, p)) {
                if (!unknown.empty()) unknown += ", ";
                unknown += name;
                continue;
            }
            // An explicitly requested profile the host cannot emit is dropped,
            // but LOUDLY. Silently omitting it produces a package that renders
            // nothing on that target — the failure mode this whole check
            // exists to prevent.
            if (!assetlib::profileCookableOnThisHost(p)) {
                if (!uncookable.empty()) uncookable += ", ";
                uncookable += name;
                continue;
            }
            out.push_back(p);
        }
        // Once per process. resolveProfiles() is also called from
        // settingsFingerprint(), which the pipeline evaluates repeatedly per
        // asset — without this the same warning buries the actual cook log.
        static std::once_flag warnOnce;
        std::call_once(warnOnce, [&] {
            if (!unknown.empty())
                LOG_WARN("ShaderCooker", "unknown profile(s) in "
                         "COOK_SHADER_PROFILES: %s", unknown.c_str());
            if (!uncookable.empty())
                LOG_WARN("ShaderCooker", "profile(s) %s cannot be compiled on "
                         "this host — that target needs its own cook runner",
                         uncookable.c_str());
        });
        if (out.empty() && whyEmpty)
            *whyEmpty = "COOK_SHADER_PROFILES named no profile this host can emit";
        return out;
    }

    for (uint32_t p = 0; p < assetlib::kProfileCount; ++p)
        if (assetlib::profileCookableOnThisHost(p)) out.push_back(p);
    if (out.empty() && whyEmpty)
        *whyEmpty = "this host can emit no shader profiles at all";
    return out;
}

std::vector<uint32_t> ShaderCooker::profilesFor(const char* renderer, std::string* whyEmpty) {
    std::string why;
    std::vector<uint32_t> out;
    for (uint32_t p : resolveProfiles(&why))
        if (std::string(assetlib::profileRenderer(p)) == renderer) out.push_back(p);
    if (out.empty() && whyEmpty)
        *whyEmpty = why.empty() ? std::string("no profile of the ") + renderer
                                  + " renderer is being cooked (COOK_SHADER_PROFILES)"
                                : why;
    return out;
}

assetlib::SettingsFingerprint
ShaderCooker::settingsFingerprint(const assetlib::CookContext& ctx) const {
    ShaderManifest man;
    if (!parseShaderManifest(slurp(ctx.sourcePath), ctx.sourcePath.parent_path(), man).ok)
        return "unparsed";   // cook() fails it by name
    // No profile to cook for: the shader fails here, by name, before a cook
    // is spent finding that out (WO-117).
    std::string whyEmpty;
    const auto profiles = profilesFor(man.renderer.c_str(), &whyEmpty);
    if (profiles.empty())
        return assetlib::SettingsFingerprint::failed("no shader profiles to cook — " + whyEmpty);
    std::string fp = "profiles=";
    for (uint32_t p : profiles) { fp += assetlib::profileName(p); fp += ','; }
    // The sources are declared inputs (below); what is not a file's content
    // is the compiler. slangc is pinned (DR-0013): its version is the recipe,
    // not its path. bgfx's container is the cooker's own code, keyed by
    // kVersion.
    const std::string v = slangcVersion(findSlangc());
    if (v.empty())
        return assetlib::SettingsFingerprint::failed(
            "\"" + man.name + "\" needs slangc, which was not found (ENGINE_SLANGC)");
    fp += ";slangc=" + v;
    // A metallib is slangc's Metal source compiled by Apple's Metal compiler:
    // that compiler is the recipe too.
    if (std::find(profiles.begin(), profiles.end(), uint32_t(assetlib::kProfileMetallib)) != profiles.end()) {
        const std::string metal = metalCompilerVersion();
        if (metal.empty())
            return assetlib::SettingsFingerprint::failed(
                "\"" + man.name + "\" needs the Metal compiler (xcrun metal), which does not run");
        fp += ";metal=" + metal;
    }
    return fp;
}

// Both stage sources, TRANSITIVELY through `import` and #include, so editing
// a shared module re-cooks the shaders that import it. The scan is a plain
// text scan rather than a preprocessor: an include inside a currently-false
// #if is still declared. That over-approximates — an edit to it re-cooks when
// it need not have — which is the safe direction, because under-approximating
// serves stale bytecode and looks like "my edit did nothing".
std::vector<fs::path>
ShaderCooker::declaredInputs(const assetlib::CookContext& ctx) const {
    ShaderManifest man;
    if (!parseShaderManifest(slurp(ctx.sourcePath), ctx.sourcePath.parent_path(),
                             man).ok)
        return {};
    std::vector<fs::path> out;
    std::string why;
    // Past the limit, what was found: cook() refuses that shader, so no bytes
    // are ever cached under a key that missed a file.
    collectSourceTree({man.vertexPath, man.fragmentPath}, includeDirsFor(man, ctx.sourcePath.parent_path()), out, why);
    return out;
}

size_t ShaderCooker::estimatePeakBytes(const assetlib::CookContext&) const {
    // Compiles run in child processes, so the cooker's own heap stays small;
    // what the budget must account for is the child's peak. slangc on one
    // shader is tens of MB, and variants run sequentially within a cook, so
    // one child's worth is the right figure.
    return (size_t)192 << 20;
}

assetlib::CookResult ShaderCooker::cook(const assetlib::CookContext& ctx) {
    assetlib::CookResult res;

    // ── 1. manifest ─────────────────────────────────────────────────────────
    const std::string text = slurp(ctx.sourcePath);
    if (text.empty()) {
        res.error = "cannot read " + ctx.sourcePath.string();
        return res;
    }
    ShaderManifest man;
    const auto parsed = parseShaderManifest(text, ctx.sourcePath.parent_path(), man);
    if (!parsed.ok) {
        res.error = "invalid .shader: " + parsed.error;
        return res;
    }

    std::error_code ec;
    for (const auto* p : { &man.vertexPath, &man.fragmentPath }) {
        if (!fs::exists(*p, ec)) {
            res.error = "shader source not found: " + p->string();
            return res;
        }
    }

    {   // The whole tree is the key, or there is no cook (declaredInputs).
        std::vector<fs::path> tree;
        std::string why;
        if (!collectSourceTree({man.vertexPath, man.fragmentPath}, includeDirsFor(man, ctx.sourcePath.parent_path()),
                               tree, why)) {
            res.error = "\"" + man.name + "\": " + why;
            return res;
        }
    }

    // ── 2. what to target ───────────────────────────────────────────────────
    std::string whyEmpty;
    const auto profiles = profilesFor(man.renderer.c_str(), &whyEmpty);
    if (profiles.empty()) {
        res.error = "no shader profiles to cook — " + whyEmpty;
        return res;
    }
    const fs::path exe = findSlangc();
    if (exe.empty()) {
        res.error = "\"" + man.name + "\" needs slangc, which was not found — set "
                    "ENGINE_SLANGC or configure with -DENGINE_SLANGC";
        return res;
    }
    if (man.renderer == "wgpu") return cookWgsl(ctx, man, profiles, exe);
    if (man.renderer == "librhi") return cookLibrhi(ctx, man, profiles, exe);

    // ── 3. compile the matrix ───────────────────────────────────────────────
    // bgfx's (WO-147): each stage to SPIR-V once a variant (and to DXBC when
    // that is a target), then bgfx's container around it for each profile.
    assetlib::ShaderAsset out;
    out.name     = man.name;
    out.renderer = "bgfx";
    out.params   = man.params;
    out.samplers = man.samplers;
    for (const auto& f : man.features) out.features.push_back(f.name);

    const bool wantDxbc = std::find(profiles.begin(), profiles.end(),
                                    (uint32_t)assetlib::kProfileDxbc) != profiles.end();
    const uint32_t variants = man.variantCount();
    // Warnings repeat across every variant and profile; report each once.
    std::set<std::string> warned;

    // Say the workload up front. A cook that suddenly takes minutes should be
    // explicable from the log without re-deriving the matrix in your head.
    LOG_INFO("ShaderCooker", "%s: %u variant(s) x 2 stage(s) x %d target(s) = %zu slangc "
             "invocation(s), for %zu profile(s)", man.name.c_str(), variants, wantDxbc ? 2 : 1,
             (size_t)variants * 2 * (wantDxbc ? 2 : 1), profiles.size());

    for (uint32_t mask = 0; mask < variants; ++mask) {
        SlangRequest req;
        req.includeDirs = includeDirsFor(man, ctx.sourcePath.parent_path());
        req.defines     = man.definesFor(mask);
        std::vector<uint32_t> spirv[2];
        CompileResult dxbc[2];
        for (int s = 0; s < 2; ++s) {
            req.stage  = s == 0 ? ShaderStage::Vertex : ShaderStage::Fragment;
            req.source = s == 0 ? man.vertexPath : man.fragmentPath;
            req.entry  = s == 0 ? man.vsEntry : man.fsEntry;
            for (const SlangTarget t : { SlangTarget::BgfxSpirv, SlangTarget::Dxbc }) {
                if (t == SlangTarget::Dxbc && !wantDxbc) continue;
                CompileResult c = compileSlang(exe, req, t);
                if (!c.ok || (t == SlangTarget::BgfxSpirv && c.bytecode.size() % 4 != 0)) {
                    res.error = man.name + " [mask " + std::to_string(mask) + "] "
                              + (s == 0 ? "vertex " : "fragment ") + req.entry
                              + (t == SlangTarget::Dxbc ? " (dxbc): " : ": ")
                              + (c.ok ? "SPIR-V is not whole words" : c.error)
                              + (c.diagnostics.empty() ? "" : "\n" + c.diagnostics);
                    return res;
                }
                if (t == SlangTarget::Dxbc) {
                    dxbc[s] = std::move(c);
                } else {
                    spirv[s].resize(c.bytecode.size() / 4);
                    std::memcpy(spirv[s].data(), c.bytecode.data(), c.bytecode.size());
                }
            }
        }

        for (uint32_t profile : profiles) {
            std::vector<uint8_t> bin[2];
            for (int s = 0; s < 2; ++s) {
                BgfxShaderIn in;
                in.spirv = spirv[s].data();
                in.words = spirv[s].size();
                in.stage = s == 0 ? 'v' : 'f';
                in.target = profile == assetlib::kProfileMetal ? BgfxTarget::Metal
                          : profile == assetlib::kProfileDxbc  ? BgfxTarget::Dxbc
                                                               : BgfxTarget::Spirv;
                in.dxbc = dxbc[s].bytecode.data();
                in.dxbcSize = dxbc[s].bytecode.size();
                std::string why;
                if (!bgfxContainer(in, bin[s], why)) {
                    res.error = man.name + " [" + assetlib::profileName(profile) + " mask "
                              + std::to_string(mask) + "] " + (s == 0 ? "vertex: " : "fragment: ")
                              + why;
                    return res;
                }
            }
            // bgfx refuses a program whose vertex outputs are not its
            // fragment inputs (the container's hashes): said here, by name,
            // rather than as a material that draws nothing.
            uint32_t vsOut = 0, fsIn = 0;
            std::memcpy(&vsOut, bin[0].data() + 8, 4);
            std::memcpy(&fsIn, bin[1].data() + 4, 4);
            if (vsOut != fsIn) {
                res.error = man.name + " [mask " + std::to_string(mask) + "]: the vertex stage's "
                            "outputs are not the fragment stage's inputs (bgfx would refuse the "
                            "program): declare them as one struct both stages use";
                return res;
            }

            // ── 4. verify the declaration against the real uniform table ────
            // EVERY variant, not just the first. The declared interface is a
            // contract the shader must satisfy under ALL feature combinations
            // and on ALL backends, and nothing else enforces that:
            //
            //   • a parameter guarded by #ifdef would verify on the variant
            //     that defines it and silently write nowhere on the ones that
            //     don't. Conditional MATERIAL PARAMETERS are therefore not
            //     allowed — a feature may add engine-driven uniforms (those
            //     only warn), but it may not remove a declared one.
            //   • backends differ: a uniform the D3D compiler eliminates can
            //     vanish from one profile's table while surviving in another.
            {
                const Reflection rv = reflectShaderBinary(bin[0].data(), bin[0].size());
                const Reflection rf = reflectShaderBinary(bin[1].data(), bin[1].size());
                const VerifyResult v = verifyInterface(man.params, man.samplers, rv, rf);
                // Warnings are about the SHADER, not about a variant, so they
                // are reported once however many variants repeat them.
                for (const auto& w : v.warnings)
                    if (warned.insert(w).second)
                        LOG_INFO("ShaderCooker", "%s: %s", man.name.c_str(), w.c_str());
                if (!v.ok) {
                    res.error = "declared interface does not match the compiled "
                                "shader [" + std::string(assetlib::profileName(profile))
                              + ", feature mask 0x" + hex(mask) + "]:\n  "
                              + v.joined();
                    return res;
                }
            }

            assetlib::ShaderVariant var;
            var.featureMask = mask;
            var.profile     = profile;
            var.vsOffset    = (uint32_t)out.blob.size();
            var.vsSize      = (uint32_t)bin[0].size();
            out.blob.insert(out.blob.end(), bin[0].begin(), bin[0].end());
            var.fsOffset    = (uint32_t)out.blob.size();
            var.fsSize      = (uint32_t)bin[1].size();
            out.blob.insert(out.blob.end(), bin[1].begin(), bin[1].end());
            out.variants.push_back(var);
        }
    }

    if (!assetlib::saveShader(out, ctx.outputPath)) {
        res.error = "failed to write " + ctx.outputPath.string();
        return res;
    }

    std::string profileList;
    for (uint32_t p : profiles) {
        if (!profileList.empty()) profileList += ',';
        profileList += assetlib::profileName(p);
    }
    LOG_INFO("ShaderCooker", "%s — %u variant(s) x %zu profile(s) [%s], %.1f KB",
             man.name.c_str(), variants, profiles.size(), profileList.c_str(),
             (double)out.blob.size() / 1024.0);

    res.success = true;
    return res;
}

// Slang to WGSL for the wgpu renderer (WO-146): every feature combination,
// each stage its own compile so a variant has a vertex and a fragment slice as
// a bgfx one does, the entry points keeping their names.
assetlib::CookResult ShaderCooker::cookWgsl(const assetlib::CookContext& ctx,
                                            const ShaderManifest& man,
                                            const std::vector<uint32_t>& profiles,
                                            const fs::path& exe) {
    assetlib::CookResult res;
    assetlib::ShaderAsset out;
    out.name     = man.name;
    out.renderer = "wgpu";
    out.vsEntry  = man.vsEntry;
    out.fsEntry  = man.fsEntry;
    out.samplers = man.samplers;
    for (const auto& f : man.features) out.features.push_back(f.name);

    // Every variant and both stages must bind the same resources: the
    // renderer lays out one bind group per shader, and a feature that added or
    // moved a texture would draw some variants with the wrong one bound.
    bool haveBindings = false;
    auto sameBindings = [](const std::vector<assetlib::ShaderBinding>& a,
                           const std::vector<assetlib::ShaderBinding>& b) {
        if (a.size() != b.size()) return false;
        for (size_t i = 0; i < a.size(); ++i)
            if (a[i].name != b[i].name || a[i].group != b[i].group
                || a[i].binding != b[i].binding || a[i].kind != b[i].kind)
                return false;
        return true;
    };

    const uint32_t variants = man.variantCount();
    for (uint32_t profile : profiles) {
        for (uint32_t mask = 0; mask < variants; ++mask) {
            SlangRequest req;
            req.includeDirs = includeDirsFor(man, ctx.sourcePath.parent_path());
            req.defines     = man.definesFor(mask);
            CompileResult stage[2];
            for (int s = 0; s < 2; ++s) {
                req.stage = s == 0 ? ShaderStage::Vertex : ShaderStage::Fragment;
                req.entry = s == 0 ? man.vsEntry : man.fsEntry;
                req.source = s == 0 ? man.vertexPath : man.fragmentPath;
                stage[s] = compileSlang(exe, req, SlangTarget::Wgsl);
                if (!stage[s].ok) {
                    res.error = man.name + " [" + assetlib::profileName(profile) + " mask "
                              + std::to_string(mask) + "] " + req.entry + ": " + stage[s].error
                              + (stage[s].diagnostics.empty() ? "" : "\n" + stage[s].diagnostics);
                    return res;
                }
                std::vector<assetlib::ShaderBinding> b;
                std::string why;
                if (!readSlangBindings(stage[s].reflection, b, why)) {
                    res.error = man.name + " " + req.entry + ": " + why;
                    return res;
                }
                std::vector<assetlib::ShaderVertexInput> vin;
                const std::string wgsl(stage[s].bytecode.begin(), stage[s].bytecode.end());
                if (!readSlangVertexInputs(stage[s].reflection, wgsl, req.entry, vin, why)) {
                    res.error = man.name + " [mask " + std::to_string(mask) + "] " + req.entry
                              + ": " + why;
                    return res;
                }
                if (s == 0) {
                    // One vertex layout per shader, as one bind group: a
                    // feature may not change what a mesh must carry.
                    auto same = [](const auto& a, const auto& b) {
                        if (a.size() != b.size()) return false;
                        for (size_t k = 0; k < a.size(); ++k)
                            if (a[k].attribute != b[k].attribute || a[k].location != b[k].location)
                                return false;
                        return true;
                    };
                    if (mask == 0 && profile == profiles.front()) out.vertexInputs = vin;
                    else if (!same(out.vertexInputs, vin)) {
                        res.error = man.name + " [mask " + std::to_string(mask) + "] " + req.entry
                                  + " reads different vertex inputs from the first variant: a "
                                    "feature may not add, remove or move one";
                        return res;
                    }
                }
                if (!haveBindings) {
                    out.bindings = std::move(b);
                    haveBindings = true;
                } else if (!sameBindings(out.bindings, b)) {
                    res.error = man.name + " [mask " + std::to_string(mask) + "] " + req.entry
                              + " binds different resources from the first variant: a feature "
                                "may not add, remove or move a texture or sampler";
                    return res;
                }
            }
            assetlib::ShaderVariant var;
            var.featureMask = mask;
            var.profile     = profile;
            var.vsOffset    = (uint32_t)out.blob.size();
            var.vsSize      = (uint32_t)stage[0].bytecode.size();
            out.blob.insert(out.blob.end(), stage[0].bytecode.begin(), stage[0].bytecode.end());
            var.fsOffset    = (uint32_t)out.blob.size();
            var.fsSize      = (uint32_t)stage[1].bytecode.size();
            out.blob.insert(out.blob.end(), stage[1].bytecode.begin(), stage[1].bytecode.end());
            out.variants.push_back(var);
        }
    }
    // One bind group, for now: the renderer has one per shader.
    for (const auto& b : out.bindings)
        if (b.group != 0) {
            res.error = man.name + ": \"" + b.name + "\" is in space " + std::to_string(b.group)
                      + "; a Slang shader's resources are in space 0 for now";
            return res;
        }
    // Each declared sampler is a Texture2D the shader has, and binds where
    // the shader put it: the binding is the shader's, not the material's.
    for (auto& smp : out.samplers) {
        const assetlib::ShaderBinding* hit = nullptr;
        for (const auto& b : out.bindings)
            if (b.name == smp.name) { hit = &b; break; }
        if (!hit || hit->kind != assetlib::kBindTexture2D) {
            std::string have;
            for (const auto& b : out.bindings)
                if (b.kind == assetlib::kBindTexture2D) have += (have.empty() ? "" : ", ") + b.name;
            res.error = man.name + ": sampler \"" + smp.name + "\" is declared, but the shader has "
                        "no Texture2D of that name (it has: " + (have.empty() ? "none" : have) + ")";
            return res;
        }
        smp.stage = hit->binding;
    }

    if (!assetlib::saveShader(out, ctx.outputPath)) {
        res.error = "failed to write " + ctx.outputPath.string();
        return res;
    }
    LOG_INFO("ShaderCooker", "%s — Slang, %u variant(s) for wgpu, %.1f KB of WGSL",
             man.name.c_str(), variants, (double)out.blob.size() / 1024.0);
    res.success = true;
    return res;
}

// Slang to a metallib for the librhi renderer (WO-090): every feature
// combination, each stage its own compile (a metallib holding that entry
// alone), as wgpu's. librhi has no bind groups and no vertex buffers: a
// shader reaches a resource by bindless index through librhi's own globals
// (rhi_root, its heaps: rhi.bindless, rhi.indirect), and pulls its vertices by
// index. Any other global is refused by name, as is a vertex input: what a
// mesh it reads must carry is the .shader's "vertexInputs", read through
// librhi.mesh.
assetlib::CookResult ShaderCooker::cookLibrhi(const assetlib::CookContext& ctx,
                                              const ShaderManifest& man,
                                              const std::vector<uint32_t>& profiles,
                                              const fs::path& exe) {
    assetlib::CookResult res;
    if (librhiShaderDir().empty()) {
        res.error = "\"" + man.name + "\" is a librhi shader, and this build has no librhi "
                    "(its shaders/ are the include path librhi's shaders import)";
        return res;
    }
    assetlib::ShaderAsset out;
    out.name     = man.name;
    out.renderer = "librhi";
    out.vsEntry  = man.vsEntry;
    out.fsEntry  = man.fsEntry;
    out.samplers = man.samplers;   // each one's stage is its slot (shader_manifest.h)
    // What a mesh must carry, by attribute (the renderer refuses one that
    // lacks any); the location is its place in the list.
    for (uint32_t i = 0; i < uint32_t(man.vertexAttributes.size()); ++i)
        out.vertexInputs.push_back({man.vertexAttributes[i], i});
    for (const auto& f : man.features) out.features.push_back(f.name);

    const uint32_t variants = man.variantCount();
    for (uint32_t profile : profiles) {
        for (uint32_t mask = 0; mask < variants; ++mask) {
            SlangRequest req;
            req.includeDirs = includeDirsFor(man, ctx.sourcePath.parent_path());
            req.defines     = man.definesFor(mask);
            CompileResult stage[2];
            for (int s = 0; s < 2; ++s) {
                req.stage  = s == 0 ? ShaderStage::Vertex : ShaderStage::Fragment;
                req.entry  = s == 0 ? man.vsEntry : man.fsEntry;
                req.source = s == 0 ? man.vertexPath : man.fragmentPath;
                const std::string where = man.name + " [" + assetlib::profileName(profile) + " mask "
                                        + std::to_string(mask) + "] " + req.entry;
                stage[s] = compileSlang(exe, req, SlangTarget::Metallib);
                if (!stage[s].ok) {
                    res.error = where + ": " + stage[s].error
                              + (stage[s].diagnostics.empty() ? "" : "\n" + stage[s].diagnostics);
                    return res;
                }
                std::vector<assetlib::ShaderBinding> b;
                std::string why;
                if (!readSlangBindings(stage[s].reflection, b, why)) {
                    res.error = where + ": " + why;
                    return res;
                }
                for (const auto& g : b)
                    if (g.name.rfind("rhi_", 0) != 0) {
                        res.error = where + ": binds \"" + g.name + "\" of its own; a librhi "
                                    "shader binds nothing, and reaches a resource by bindless "
                                    "index (rhi.bindless)";
                        return res;
                    }
                // No vertex buffers in librhi: a vertex input could never be
                // fed. Its index is read through rhi_vertexIndex(SV_VertexID).
                std::vector<std::pair<std::string, std::string>> vin;
                if (!readSlangVertexInputNames(stage[s].reflection, req.entry, vin, why)) {
                    res.error = where + ": " + why;
                    return res;
                }
                if (!vin.empty()) {
                    res.error = where + ": reads vertex input \"" + vin[0].first + "\" ("
                              + vin[0].second + "); librhi has no vertex buffers, a vertex "
                                "shader pulls its data by index (rhi_vertexIndex)";
                    return res;
                }
            }
            assetlib::ShaderVariant var;
            var.featureMask = mask;
            var.profile     = profile;
            var.vsOffset    = (uint32_t)out.blob.size();
            var.vsSize      = (uint32_t)stage[0].bytecode.size();
            out.blob.insert(out.blob.end(), stage[0].bytecode.begin(), stage[0].bytecode.end());
            var.fsOffset    = (uint32_t)out.blob.size();
            var.fsSize      = (uint32_t)stage[1].bytecode.size();
            out.blob.insert(out.blob.end(), stage[1].bytecode.begin(), stage[1].bytecode.end());
            out.variants.push_back(var);
        }
    }
    if (!assetlib::saveShader(out, ctx.outputPath)) {
        res.error = "failed to write " + ctx.outputPath.string();
        return res;
    }
    LOG_INFO("ShaderCooker", "%s — Slang, %u variant(s) for librhi, %.1f KB of metallib",
             man.name.c_str(), variants, (double)out.blob.size() / 1024.0);
    res.success = true;
    return res;
}
