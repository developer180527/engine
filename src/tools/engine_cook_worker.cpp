// engine_cook_worker — cook EXACTLY ONE asset in an isolated child process.
//
//   engine_cook_worker <sourcePath> <outputPath> <resultPath> <memCapMB>
//
// Spawned by CookPipeline (never run by hand). The whole point is blast
// containment: Assimp/stb parsing a corrupt file can SIGSEGV, SIGBUS, or
// abort() — none of which a try/catch can trap. In here, that kills THIS
// process; the pipeline reaps the signal and marks one asset failed while
// the editor keeps running. The memory cap is a real setrlimit, so a
// runaway import hits bad_alloc inside its own sandbox instead of OOM-ing
// the machine.
//
// Outcome protocol: a sidecar result file (never stdout — cookers print
// freely). See runWorkerProcess() in cook_pipeline.cpp:
//     RESULT ok|skip|fail
//     ERROR  <single-line message>
//     OUTPUT <extra output path>     (mesh's sibling .ctex files)
//     DEP    <uuid>
// wrapped in the magic/END frame defined by assetlib/cook_result_file.h, so a
// write this process does not finish is detectably incomplete rather than
// reading as a success that lost its OUTPUT lines.
// Exit code 0 means "result file written"; anything else means crash.
//
// ── This is NOT an Add-on, and deliberately does not speak that protocol ─────
// tool-ecosystem.md §8 named this the next tool to convert to
// engine/addon_protocol.h. Investigating it says no, and the reason is worth
// keeping so nobody spends a week rediscovering it.
//
// An Add-on is a tool reached across a boundary that has to be STABLE, because
// the thing on the other side was built separately — a different version, a
// different vendor, possibly untrusted. Everything the protocol adds serves that:
// version negotiation, a discovery manifest, a self-describing record vocabulary.
//
// None of it applies here. This process is fork/exec'd by assetlib, from the same
// build, in the same repository, always in lockstep — `dispatchCook` and this
// binary cannot disagree about a version because they cannot exist at different
// ones. No human runs it. The editor does not drive it; a library does, as an
// implementation detail. Converting would additionally force assetlib — a
// standalone CMake project, deliberately independent of the engine SDK — to
// depend on include/engine/ to gain nothing.
//
// The isolation here is BLAST CONTAINMENT: Assimp may SIGSEGV, so put it in its
// own address space. The isolation an Add-on buys is UNTRUSTED EXTENSION. Same
// mechanism, opposite purpose, and conflating them is how a protocol grows users
// that do not need it.
//
// So the right name for this is a WORKER PROCESS, not an Add-on, and the two
// stay separate. What the Add-on work did contribute is one real bug fix — see
// `carryable` below — and the confirmation that the reserved vocabulary
// generalises: this tool's RESULT/ERROR is exactly the protocol's VERDICT/ERROR,
// which is unsurprising, since they were taken from here.
#include "assets/cookers/mesh/mesh_cooker.h"
#include "assets/cookers/texture/texture_cooker.h"
#include "assets/cookers/shader/shader_cooker.h"
#include "assets/cookers/material/material_cooker.h"
#include "assets/cookers/cook_service.h"   // defaultEngineAssetsRoot: the shaders a material may name
#include "core/assetlib_log.h"
#include "tools/cli_args.h"        // cliParseCount: the memory cap

#include <assetlib/cook_result_file.h>   // the framing, shared with the parent

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <memory>
#include <string>
#include <vector>

#include <chrono>
#include <thread>

#include <csignal>

#include "core/os/os_system.h"

static std::string oneLine(std::string s) {
    for (auto& c : s)
        if (c == '\n' || c == '\r') c = '|';
    return s;
}

// ── Why an unrepresentable path is a FAILED cook ────────────────────────────
// `ERROR` went through oneLine and `OUTPUT` did not, and OUTPUT carries a
// filesystem PATH. A newline is legal in a POSIX filename, and a sibling
// texture's path is derived from the asset's own stem (mesh_cooker.cpp), so an
// asset named with a newline in it produced a body with one more line than the
// writer counted. The frame then failed its own line-count check, and the parent
// reported "its result file is unusable: END claims N line(s), found N+1" —
// blaming this process's write for what was really a filename.
//
// The tempting fix is to sanitise the path the way ERROR is sanitised. That is
// WRONG here, and the difference is what the caller does next: the parent OPENS
// this path and registers it as a cooked sibling. A mangled path is a file that
// does not exist, so sanitising would trade a loud, if misdirected, failure for
// a DDC record pointing at nothing — a silently missing sibling, which is the
// exact class of bug the result trailer was added to prevent.
//
// So it is refused instead, with the offending name in the message. A path this
// format cannot carry is a real failure and saying so precisely beats guessing.
// `engine/addon_protocol.h` draws the same line between `record` and
// `recordExact` for the same reason.
static bool carryable(const std::string& s) {
    for (unsigned char u : s)
        if (u < 0x20 || u == 0x7f) return false;
    return true;
}

int main(int argc, char** argv) {
    engine::routeAssetLibLog();   // assetlib's messages, as the engine's (WO-117)
    // The engine's CLI contract (WO-063): --help to stdout with exit 0, a usage
    // error to stderr with exit 2. This was exit 64 (EX_USAGE); nothing read
    // it, and every other tool says 2.
    static const char* kUsage =
        "engine_cook_worker: internal tool, spawned by the cook pipeline\n"
        "usage: engine_cook_worker <source> <output> <result> <memCapMB>\n";
    for (int i = 1; i < argc; ++i)
        if (!std::strcmp(argv[i], "--help") || !std::strcmp(argv[i], "-h")) {
            std::fputs(kUsage, stdout);
            return 0;
        }
    for (int i = 1; i < argc; ++i)
        if (argv[i][0] == '-') {
            std::fprintf(stderr, "engine_cook_worker: unknown option '%s'\n%s", argv[i], kUsage);
            return 2;
        }
    if (argc != 5) {
        std::fputs(kUsage, stderr);
        return 2;
    }
    const std::filesystem::path sourcePath = argv[1];
    const std::filesystem::path outputPath = argv[2];
    const std::filesystem::path resultPath = argv[3];
    // The cap, strictly: atol read "abc" as 0, no cap at all (WO-107). 0 is
    // "no cap", as the pipeline passes it; anything but digits is refused.
    long memCapMb = 0;
    if (std::strcmp(argv[4], "0") != 0 && !cliParseCount(argv[4], 1L << 24, &memCapMb)) {
        std::fprintf(stderr, "engine_cook_worker: <memCapMB> is '%s', and it is a whole number of "
                             "megabytes, 0 for no cap\n%s", argv[4], kUsage);
        return 2;
    }

    // Hard memory cap — the pipeline's MemGovernor schedules by ESTIMATE;
    // this is the enforcement. On Windows the parent has already put this
    // process in a job object with a memory limit while it was suspended
    // (assetlib's cook dispatch), so there this does nothing.
    if (memCapMb > 0) engine::os::limitThisProcessMemory((uint64_t)memCapMb << 20);
    // The parent's cook threads are demoted; a spawned child is not. Demote it
    // so the cook stays invisible to foreground work.
    engine::os::backgroundThisProcess();

    // Fault-injection hooks for testing the containment paths end to end
    // (a crash you can't reproduce on demand is a crash path you never
    // actually verified). Trigger only when the env var value appears in
    // the source filename. These must exist on every platform, or the
    // containment tests silently stop covering the one being ported.
    if (const char* t = std::getenv("COOK_WORKER_TEST_CRASH");
        t && *t && sourcePath.filename().string().find(t) != std::string::npos) {
#if defined(_WIN32)
        // Raises STATUS_ACCESS_VIOLATION (0xC0000005), which the parent
        // classifies as a crash — the counterpart of raise(SIGSEGV).
        *(volatile int*)nullptr = 0;
#else
        raise(SIGSEGV);
#endif
    }
    if (const char* t = std::getenv("COOK_WORKER_TEST_HANG");
        t && *t && sourcePath.filename().string().find(t) != std::string::npos)
        for (;;) std::this_thread::sleep_for(std::chrono::seconds(60));

    std::vector<std::unique_ptr<assetlib::ICooker>> cookers;
    cookers.push_back(std::make_unique<MeshCooker>());
    cookers.push_back(std::make_unique<TextureCooker>());
    // Shader compiles spawn slangc, a third-party compiler stack, and wrap
    // its output with SPIRV-Cross — exactly the kind of blast radius this
    // child process exists to contain.
    cookers.push_back(std::make_unique<ShaderCooker>());
    cookers.push_back(std::make_unique<MaterialCooker>(CookService::defaultEngineAssetsRoot()));

    std::string ext = sourcePath.extension().string();
    for (auto& c : ext) c = (char)std::tolower((unsigned char)c);
    assetlib::ICooker* cooker = nullptr;
    for (auto& c : cookers)
        for (auto& e : c->extensions())
            if (e == ext) { cooker = c.get(); break; }

    std::vector<std::string>           deps;
    std::vector<std::filesystem::path> extras;
    assetlib::CookResult res;
    if (!cooker) {
        res = { .success=false,
                .error="worker has no cooker for extension: " + ext };
    } else {
        assetlib::CookContext ctx;
        ctx.sourcePath    = sourcePath;
        ctx.outputPath    = outputPath;
        ctx.addDependency = [&deps](const assetlib::UUID& u) {
            deps.push_back(u.toString());
        };
        ctx.addOutput     = [&extras](const std::filesystem::path& p) {
            extras.push_back(p);
        };
        try {
            res = cooker->cook(ctx);
        } catch (const std::exception& e) {
            res = { .success=false,
                    .error=std::string("cooker threw: ") + e.what() };
        } catch (...) {
            res = { .success=false, .error="cooker threw a non-std exception" };
        }
    }

    // Build the body in memory, then frame it. A worker killed mid-write (the
    // deadline SIGKILL, an OOM, a signal from a corrupt parse) used to leave a
    // file whose FIRST line was already "RESULT ok" and whose OUTPUT lines were
    // gone — the parent read success and shipped an asset missing its siblings.
    // That is the silently-untextured-build failure mode, arriving through the
    // IPC channel. The trailer makes truncation detectable: no END line, or a
    // line count or digest that disagrees, means incomplete.
    // Checked before the body is built, so the failure names the path rather
    // than surfacing as a line-count mismatch the parent blames on this write.
    for (const auto& p : extras) {
        if (!carryable(p.string())) {
            res = { .success=false,
                    .error="cooked output path contains a character the result "
                           "format cannot carry (a newline or control character "
                           "in the asset filename): " + oneLine(p.string()) };
            extras.clear();
            deps.clear();
            break;
        }
    }

    // The writer is cookresult::write, next to the parser that reads it, so
    // the two cannot drift; the parent accepts nothing else (WO-117).
    assetlib::cookresult::Parsed out;
    out.verdict = res.success ? "ok" : res.skipped ? "skip" : "fail";
    out.error   = oneLine(res.error);
    for (const auto& p : extras) out.outputs.push_back(p.string());
    out.deps    = deps;
    const std::string framed = assetlib::cookresult::write(out);

    // 65: the parent reports "no result". Said here too, naming the file: it
    // used to exit 65 with nothing on stderr (WO-107).
    std::ofstream f(resultPath, std::ios::binary | std::ios::trunc);
    if (!f) {
        std::fprintf(stderr, "engine_cook_worker: cannot write the result file %s: %s\n",
                     resultPath.string().c_str(), std::strerror(errno));
        return 65;
    }
    f.write(framed.data(), (std::streamsize)framed.size());
    f.flush();
    // Close before reporting success: a buffered write that only fails at close
    // would otherwise be reported as a complete result.
    f.close();
    if (!f.good()) {
        std::fprintf(stderr, "engine_cook_worker: the result file %s is incomplete: a write failed\n",
                     resultPath.string().c_str());
        return 65;
    }
    return 0;
}
