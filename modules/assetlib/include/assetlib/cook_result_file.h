#pragma once
// ── Cook worker result file: the framing, in ONE place ───────────────────────
// A cook worker reports its outcome through a sidecar file rather than stdout
// (cookers print freely, so stdout is not a channel). The payload is
// line-oriented and deliberately human-readable — you can cat one while
// debugging a failing cook:
//
//     ENGINE_COOK_RESULT 1              <- magic + version
//     RESULT ok|skip|fail
//     ERROR  <single-line message>      (0..1)
//     OUTPUT <extra output path>        (0..n — a mesh's sibling .ctex)
//     DEP    <uuid>                     (0..n)
//     END <line-count> <hex digest>     <- trailer
//
// WHY THE TRAILER EXISTS. `RESULT ok` is the FIRST body line, so a worker killed
// part-way through writing (the deadline SIGKILL, an rlimit OOM, a signal out of
// a corrupt parse) left a file that parsed as a clean success with its OUTPUT
// lines simply absent. The parent believed it, committed the asset, and shipped
// a mesh whose sibling textures were never registered — the silently-untextured
// build, arriving through the IPC channel instead of the packager. A result is
// now only valid if the trailer agrees with the body, so a partial write is
// *detectably* partial and becomes a per-asset failure.
//
// The digest is FNV-1a, not BLAKE3: this detects truncation and interrupted
// writes, and the file lives in our own temp directory alongside the output it
// describes. It is not a security boundary — anyone who can rewrite that file
// can rewrite the cooked artifact next to it, and the DDC's content hash is what
// guards the artifact itself. A 64-bit non-cryptographic digest is the right
// tool for "did this write finish".
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <string>
#include <string_view>
#include <vector>

namespace assetlib::cookresult {

inline constexpr std::string_view kMagic   = "ENGINE_COOK_RESULT";
inline constexpr int              kVersion = 1;

inline uint64_t fnv1a64(std::string_view s) {
    uint64_t h = 1469598103934665603ull;            // offset basis
    for (unsigned char c : s) { h ^= c; h *= 1099511628211ull; }
    return h;
}

// Wrap a completed body (each line already '\n'-terminated) into file contents.
inline std::string frame(std::string_view body, size_t lines) {
    char trailer[64];
    std::snprintf(trailer, sizeof(trailer), "END %zu %llx\n", lines,
                  (unsigned long long)fnv1a64(body));
    std::string out;
    out.reserve(kMagic.size() + 8 + body.size() + 40);
    out.append(kMagic).append(" ").append(std::to_string(kVersion)).append("\n");
    out.append(body);
    out.append(trailer);
    return out;
}

// Strip and validate the frame. On success `body` holds the payload lines. On
// failure `err` says what was wrong, in terms a human debugging a cook can act
// on. Never throws; every malformed shape is a `false` return.
inline bool unframe(std::string_view file, std::string& body, std::string& err) {
    body.clear();

    const size_t h = file.find('\n');
    if (h == std::string_view::npos) { err = "no header line"; return false; }
    const std::string_view header = file.substr(0, h);
    if (header.rfind(kMagic, 0) != 0) {
        err = "not a cook result file (bad magic)";
        return false;
    }
    // Version is advisory but must parse: a mismatch means the worker binary and
    // the host disagree, which is a build problem worth naming precisely.
    const std::string_view verStr = header.substr(kMagic.size());
    int ver = 0;
    if (std::sscanf(std::string(verStr).c_str(), "%d", &ver) != 1) {
        err = "header has no version"; return false;
    }
    if (ver != kVersion) {
        err = "result file version " + std::to_string(ver) + ", expected "
            + std::to_string(kVersion) + " (stale engine_cook_worker binary?)";
        return false;
    }

    // The trailer is the last '\n'-terminated line. A file that does not end in
    // a newline was cut mid-line, which is the common truncation shape.
    if (file.empty() || file.back() != '\n') {
        err = "truncated: does not end at a line boundary"; return false;
    }
    const size_t lastEnd = file.size() - 1;                  // index of final \n
    const size_t lastBeg = file.rfind('\n', lastEnd ? lastEnd - 1 : 0);
    if (lastBeg == std::string_view::npos || lastBeg < h) {
        err = "truncated: no END trailer"; return false;
    }
    const std::string_view trailer = file.substr(lastBeg + 1, lastEnd - lastBeg - 1);
    if (trailer.rfind("END ", 0) != 0) {
        err = "truncated: last line is not END (worker died mid-write)";
        return false;
    }

    unsigned long long claimedLines = 0, claimedHash = 0;
    if (std::sscanf(std::string(trailer).c_str(), "END %llu %llx",
                    &claimedLines, &claimedHash) != 2) {
        err = "malformed END trailer"; return false;
    }

    const std::string_view payload = file.substr(h + 1, lastBeg - h);
    size_t lines = 0;
    for (char c : payload) if (c == '\n') ++lines;
    if (lines != claimedLines) {
        err = "incomplete: END claims " + std::to_string(claimedLines)
            + " line(s), found " + std::to_string(lines);
        return false;
    }
    if (fnv1a64(payload) != claimedHash) {
        err = "corrupt: body digest does not match END";
        return false;
    }
    // The header and trailer exactly as frame() spells them: sscanf above
    // takes "1junk" as 1 and "00ff" as ff, and the worker writes neither.
    if (frame(payload, lines) != file) {
        err = "the header or END line is not in the form the worker writes";
        return false;
    }

    body.assign(payload);
    return true;
}

// A result's fields, as the parent reads them from a validated body.
struct Parsed {
    std::string              verdict;      // "ok", "skip" or "fail"
    std::string              error;
    std::vector<std::string> outputs;      // OUTPUT lines, in order
    std::vector<std::string> deps;         // DEP lines, in order
};

// The body a worker writes for these fields: RESULT, then ERROR if there is
// one, then each OUTPUT, then each DEP. `lines` is set for frame().
inline std::string bodyOf(const Parsed& p, size_t& lines) {
    std::string body;
    lines = 0;
    auto put = [&](std::string_view tag, std::string_view v) {
        body.append(tag).append(v).append("\n"); ++lines;
    };
    put("RESULT ", p.verdict);
    if (!p.error.empty()) put("ERROR ", p.error);
    for (const auto& o : p.outputs) put("OUTPUT ", o);
    for (const auto& d : p.deps)    put("DEP ", d);
    return body;
}

// The whole file a worker writes for these fields.
inline std::string write(const Parsed& p) {
    size_t lines = 0;
    const std::string body = bodyOf(p, lines);
    return frame(body, lines);
}

// Read the fields of a body unframe() accepted. Only what the worker writes
// is accepted, in its order: one RESULT (ok, skip or fail), at most one ERROR,
// then OUTPUT lines, then DEP lines. A second verdict, a line of another kind,
// an OUTPUT with a control character (the worker refuses those), or a DEP
// that is not a uuid is refused, naming the line. Before WO-117 the last
// RESULT won, unknown lines were skipped, and a DEP of garbage became a
// dependency on the null uuid (fuzz_cook_result_test).
inline bool parseBody(std::string_view body, Parsed& out, std::string& err) {
    out = Parsed{};
    auto isUuid = [](std::string_view v) {
        if (v.size() != 36) return false;
        for (size_t i = 0; i < 36; ++i) {
            const char c = v[i];
            if (i == 8 || i == 13 || i == 18 || i == 23) { if (c != '-') return false; }
            else if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'))) return false;
        }
        return true;
    };
    auto hasControl = [](std::string_view v) {
        for (unsigned char c : v) if (c < 0x20 || c == 0x7f) return true;
        return false;
    };
    enum Stage { kVerdict, kError, kOutput, kDep } stage = kVerdict;
    size_t at = 0, n = 0;
    while (at < body.size()) {
        size_t nl = body.find('\n', at);
        if (nl == std::string_view::npos) nl = body.size();
        const std::string_view line = body.substr(at, nl - at);
        at = nl + 1;
        ++n;
        auto refuse = [&](const char* why) {
            err = "line " + std::to_string(n) + ": " + why;
            return false;
        };
        if (stage == kVerdict) {
            if (line != "RESULT ok" && line != "RESULT skip" && line != "RESULT fail")
                return refuse("the first line is not RESULT ok, skip or fail");
            out.verdict = std::string(line.substr(7));
            stage = kError;
        } else if (line.rfind("ERROR ", 0) == 0) {
            if (stage != kError) return refuse("ERROR after OUTPUT or DEP, or a second ERROR");
            const std::string_view v = line.substr(6);
            if (v.empty() || v.find('\r') != std::string_view::npos)
                return refuse("an ERROR that is empty or holds a line break");
            out.error = std::string(v);
            stage = kOutput;
        } else if (line.rfind("OUTPUT ", 0) == 0) {
            if (stage == kDep) return refuse("OUTPUT after DEP");
            const std::string_view v = line.substr(7);
            if (v.empty() || hasControl(v)) return refuse("an OUTPUT path that is empty or holds a control character");
            out.outputs.emplace_back(v);
            stage = kOutput;
        } else if (line.rfind("DEP ", 0) == 0) {
            if (!isUuid(line.substr(4))) return refuse("a DEP that is not a uuid");
            out.deps.emplace_back(line.substr(4));
            stage = kDep;
        } else {
            return refuse("not a line the worker writes");
        }
    }
    if (stage == kVerdict) { err = "no RESULT line"; return false; }
    return true;
}

// A whole result file: the frame, then the fields.
inline bool parse(std::string_view file, Parsed& out, std::string& err) {
    std::string body;
    return unframe(file, body, err) && parseBody(body, out, err);
}

} // namespace assetlib::cookresult
