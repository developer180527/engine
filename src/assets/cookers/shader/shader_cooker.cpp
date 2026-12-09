#include "assets/cookers/shader/shader_cooker.h"
#include "assets/cookers/shader/shader_manifest.h"
#include "assets/cookers/shader/shader_reflect.h"
#include "assets/cookers/shader/shader_verify.h"
#include "assets/cookers/shader/shaderc_invoke.h"
#include "assets/cookers/shader/slang_reflect.h"
#include "assets/cookers/shader/slangc_invoke.h"
#include "core/logger.h"

#include <assetlib/ddc.h>

#include <cstdlib>
#include <mutex>
#include <fstream>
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

// Hash a stage source AND everything it #includes, transitively.
//
// Hashing only the root .sc left the same hole one level down: shading code
// factored into a shared .sh header could be edited and nothing would re-cook,
// because the .sc bytes were unchanged. Headers are not registry assets either,
// so this is the only place that can see them.
//
// `visited` makes the walk terminate on include cycles and keeps a diamond from
// being hashed twice; `depth` bounds a pathological chain. Order is stable
// because it follows the file's own include order — the hash must be
// deterministic across machines or the DDC key differs for identical input.
// Collects PATHS; the pipeline hashes them (ICooker::declaredInputs). This used
// to hash inline, which meant the shader cooker was hand-rolling the same job
// every cooker with extra file inputs had to hand-roll — and a cooker that
// simply forgot was indistinguishable from one with no extra inputs. Ordering no
// longer matters here either: computeDdcKey sorts declared inputs, so
// determinism across machines no longer rests on the include walk being stable.
void collectSourceTree(const fs::path& file, const std::vector<fs::path>& includeDirs,
                       std::set<fs::path>& visited,
                       std::vector<fs::path>& out, int depth = 0) {
    if (depth > 16) return;
    std::error_code ec;
    const fs::path canon = fs::weakly_canonical(file, ec);
    const fs::path key = ec ? file : canon;
    if (!visited.insert(key).second) return;

    const std::string text = slurp(file);
    // A file that cannot be read is still DECLARED: the pipeline keys it as
    // "missing", so the key moves when it appears. Returning early just means
    // we cannot scan it for further includes.
    out.push_back(file);
    if (text.empty()) return;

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

        std::vector<fs::path> candidates{ file.parent_path() / name };
        for (const auto& d : includeDirs) candidates.push_back(d / name);
        for (const auto& c : candidates) {
            if (fs::exists(c, ec) && fs::is_regular_file(c, ec)) {
                collectSourceTree(c, includeDirs, visited, out, depth + 1);
                break;
            }
        }
    }

    // Slang's `import a.b;` at the start of a line reads a/b.slang, beside
    // the importer or under an include directory. Scanned in every file, which
    // can only over-declare.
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
        const std::string name = mod + ".slang";
        std::vector<fs::path> candidates{ file.parent_path() / name };
        for (const auto& d : includeDirs) candidates.push_back(d / name);
        for (const auto& c : candidates) {
            if (fs::exists(c, ec) && fs::is_regular_file(c, ec)) {
                collectSourceTree(c, includeDirs, visited, out, depth + 1);
                break;
            }
        }
    }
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
    const auto profiles = profilesFor(man.renderer(), &whyEmpty);
    if (profiles.empty())
        return assetlib::SettingsFingerprint::failed("no shader profiles to cook — " + whyEmpty);
    std::string fp = "profiles=";
    for (uint32_t p : profiles) { fp += assetlib::profileName(p); fp += ','; }

    if (man.isSlang()) {
        // slangc is pinned (DR-0013); its version is the recipe, not its path.
        const std::string v = slangcVersion(findSlangc());
        if (v.empty())
            return assetlib::SettingsFingerprint::failed(
                "\"" + man.name + "\" is Slang, and slangc was not found (ENGINE_SLANGC)");
        return fp + ";slangc=" + v;
    }

    // The .sc STAGE SOURCES moved to declaredInputs() below — they are files,
    // and the pipeline hashes declared files into the key. What stays here is
    // everything that is NOT a file's content.

    // The compiler is part of the recipe. Two shaderc builds can emit different
    // bytecode from identical source, so keying on source alone would let a
    // stale blob survive a bgfx upgrade — and the symptom would be a shader
    // that fails to load on some backends only.
    const fs::path exe = findShaderc();
    std::error_code ec;
    fp += ";shaderc=";
    fp += exe.empty() ? "none" : exe.filename().string();
    if (!exe.empty()) {
        const auto t = fs::last_write_time(exe, ec);
        if (!ec) fp += "@" + std::to_string((long long)t.time_since_epoch().count());
    }
    return fp;
}

// Every .sc stage source, TRANSITIVELY through #include, so editing a shared .sh
// header re-cooks the shaders that include it. The include scan is a plain text
// scan rather than a preprocessor: an include inside a currently-false #if is
// still declared. That over-approximates — an edit to it re-cooks when it need
// not have — which is the safe direction, because under-approximating serves
// stale bytecode and looks like "my edit did nothing".
std::vector<fs::path>
ShaderCooker::declaredInputs(const assetlib::CookContext& ctx) const {
    ShaderManifest man;
    if (!parseShaderManifest(slurp(ctx.sourcePath), ctx.sourcePath.parent_path(),
                             man).ok)
        return {};
    std::set<fs::path>    visited;
    std::vector<fs::path> out;
    if (man.isSlang()) {
        collectSourceTree(man.slangPath, {}, visited, out);
        return out;
    }
    const std::vector<fs::path> incs = defaultIncludeDirs();
    for (const auto* p : { &man.vertexPath, &man.fragmentPath, &man.varyingPath })
        collectSourceTree(*p, incs, visited, out);
    return out;
}

size_t ShaderCooker::estimatePeakBytes(const assetlib::CookContext&) const {
    // Compiles run in child processes, so the cooker's own heap stays small;
    // what the budget must account for is the child's peak. glslang +
    // SPIRV-Cross on one shader is tens of MB, and variants run sequentially
    // within a cook, so one child's worth is the right figure.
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

    if (man.isSlang()) return cookSlang(ctx, man);

    std::error_code ec;
    for (const auto* p : { &man.vertexPath, &man.fragmentPath }) {
        if (!fs::exists(*p, ec)) {
            res.error = "shader source not found: " + p->string();
            return res;
        }
    }

    // ── 2. what to target ───────────────────────────────────────────────────
    std::string whyEmpty;
    const auto profiles = profilesFor("bgfx", &whyEmpty);
    if (profiles.empty()) {
        res.error = "no shader profiles to cook — " + whyEmpty;
        return res;
    }
    const fs::path shadercExe = findShaderc();
    if (shadercExe.empty()) {
        res.error = "shaderc not found — set ENGINE_SHADERC or build bgfx::shaderc";
        return res;
    }

    // ── 3. compile the matrix ───────────────────────────────────────────────
    assetlib::ShaderAsset out;
    out.name     = man.name;
    out.renderer = "bgfx";
    out.params   = man.params;
    out.samplers = man.samplers;
    for (const auto& f : man.features) out.features.push_back(f.name);

    // bgfx's own headers first (every .sc includes bgfx_shader.sh), then the
    // shader's own directory so a project can include its own .sh files.
    std::vector<fs::path> includes = defaultIncludeDirs();
    includes.push_back(man.vertexPath.parent_path());
    if (ctx.sourcePath.parent_path() != man.vertexPath.parent_path())
        includes.push_back(ctx.sourcePath.parent_path());

    const uint32_t variants = man.variantCount();
    // Warnings repeat across every variant and profile; report each once.
    std::set<std::string> warned;

    // Say the workload up front. A cook that suddenly takes minutes should be
    // explicable from the log without re-deriving 2^features x profiles x 2 in
    // your head — this is the number CI diagnostics need.
    LOG_INFO("ShaderCooker", "%s: %u variant(s) x %zu profile(s) x 2 stage(s) "
             "= %zu shaderc invocation(s)", man.name.c_str(), variants,
             profiles.size(), (size_t)variants * profiles.size() * 2);

    for (uint32_t profile : profiles) {
        for (uint32_t mask = 0; mask < variants; ++mask) {
            CompileRequest req;
            req.varyingDef  = man.varyingPath;
            req.includeDirs = includes;
            req.defines     = man.definesFor(mask);
            req.profile     = profile;

            req.source = man.vertexPath;
            req.stage  = ShaderStage::Vertex;
            const CompileResult vs = compileShader(shadercExe, req);
            if (!vs.ok) {
                res.error = man.name + " [" + assetlib::profileName(profile)
                          + " mask " + std::to_string(mask) + "] vertex: "
                          + vs.error
                          + (vs.diagnostics.empty() ? "" : "\n" + vs.diagnostics);
                return res;
            }

            req.source = man.fragmentPath;
            req.stage  = ShaderStage::Fragment;
            const CompileResult fsr = compileShader(shadercExe, req);
            if (!fsr.ok) {
                res.error = man.name + " [" + assetlib::profileName(profile)
                          + " mask " + std::to_string(mask) + "] fragment: "
                          + fsr.error
                          + (fsr.diagnostics.empty() ? "" : "\n" + fsr.diagnostics);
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
            //   • backends differ. A uniform unused after SPIRV-Cross's dead-
            //     code elimination can vanish from one profile's uniform table
            //     while surviving in another, so checking metal alone would
            //     ship a broken Vulkan build.
            //
            // Verifying once was a real hole: it skipped 2^n × profiles − 1 of
            // the compiled outputs.
            {
                const Reflection rv = reflectShaderBinary(vs.bytecode.data(),
                                                          vs.bytecode.size());
                const Reflection rf = reflectShaderBinary(fsr.bytecode.data(),
                                                          fsr.bytecode.size());
                const VerifyResult v = verifyInterface(man.params, man.samplers,
                                                       rv, rf);
                // Warnings are about the SHADER, not about a variant, so they
                // are reported once however many variants repeat them.
                for (const auto& w : v.warnings)
                    if (warned.insert(w).second)
                        LOG_INFO("ShaderCooker", "%s: %s", man.name.c_str(),
                                 w.c_str());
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
            var.vsSize      = (uint32_t)vs.bytecode.size();
            out.blob.insert(out.blob.end(), vs.bytecode.begin(), vs.bytecode.end());
            var.fsOffset    = (uint32_t)out.blob.size();
            var.fsSize      = (uint32_t)fsr.bytecode.size();
            out.blob.insert(out.blob.end(), fsr.bytecode.begin(), fsr.bytecode.end());
            out.variants.push_back(var);
        }
    }

    // The .sc sources are inputs, but they are not registry assets, so they
    // cannot be reported through addDependency (which takes a UUID). Editing a
    // .sc therefore does NOT currently invalidate the cooked shader — see the
    // known limitation in src/assets/cookers/shader/info.md.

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
assetlib::CookResult ShaderCooker::cookSlang(const assetlib::CookContext& ctx,
                                             const ShaderManifest& man) {
    assetlib::CookResult res;
    std::error_code ec;
    if (!fs::exists(man.slangPath, ec)) {
        res.error = "shader source not found: " + man.slangPath.string();
        return res;
    }
    std::string whyEmpty;
    const auto profiles = profilesFor("wgpu", &whyEmpty);
    if (profiles.empty()) {
        res.error = "no shader profiles to cook — " + whyEmpty;
        return res;
    }
    const fs::path exe = findSlangc();
    if (exe.empty()) {
        res.error = "\"" + man.name + "\" is Slang, and slangc was not found — set "
                    "ENGINE_SLANGC or configure with -DENGINE_SLANGC";
        return res;
    }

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
            req.source      = man.slangPath;
            req.includeDirs = { man.slangPath.parent_path() };
            req.defines     = man.definesFor(mask);
            CompileResult stage[2];
            for (int s = 0; s < 2; ++s) {
                req.stage = s == 0 ? ShaderStage::Vertex : ShaderStage::Fragment;
                req.entry = s == 0 ? man.vsEntry : man.fsEntry;
                stage[s] = compileSlangToWgsl(exe, req);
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
