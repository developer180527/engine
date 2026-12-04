// ── fuzz_cook_result_test — the cook worker's result file ───────────────────
// A cook runs in a child process (engine_cook_worker), which reports through a
// small framed file (assetlib/cook_result_file.h). The parent reads it and
// acts on it: it registers each OUTPUT as a cooked sibling and records each
// DEP as a dependency. The child is running a cooker over a source file that
// may be hostile, and can be killed at any byte of its write, so the file is
// read as untrusted. cook_hardening_test truncates it; this mutates it.
//
// Each case writes a result the way the worker does (random verdict, error,
// outputs and deps), then one of:
//   intact      the file as written;
//   bytes       bytes of the framed file flipped, set, inserted, removed,
//               lines repeated or dropped, or the file cut;
//   reframed    the BODY mutated the same ways and framed again, with a
//               correct trailer: a file no trailer check can refuse, as a
//               worker that wrote nonsense would leave.
//
// Properties, per case:
//   1. No crash, no ASan or UBSan report (the sanitizer lanes run this).
//   2. The file as written is read back to the same fields.
//   3. A file that is accepted is, byte for byte, the file the worker writes
//      for the fields that were read (cookresult::write). So nothing the
//      worker cannot write reaches the parent: no second verdict, no line of
//      an unknown kind, no DEP that is not a uuid, no header or trailer
//      spelled another way.
#include <cstdio>
#include <string>
#include <vector>

#include <assetlib/cook_result_file.h>

#include "fuzz/fuzz.h"

namespace {

// Bump when the generator's meaning changes (see fuzz::ReproKey).
constexpr uint32_t kGeneratorVersion = 1;

namespace cr = assetlib::cookresult;

std::string randomUuid(fuzz::Rng& r) {
    static const char kHex[] = "0123456789abcdef";
    std::string s;
    for (int i = 0; i < 32; ++i) {
        if (i == 8 || i == 12 || i == 16 || i == 20) s += '-';
        s += kHex[r.below(16)];
    }
    return s;
}

// Text a worker can write: printable bytes, and for an error the bytes above
// 0x7f too (oneLine only replaces line breaks).
std::string randomText(fuzz::Rng& r, uint32_t maxLen, bool high) {
    std::string s;
    const uint32_t n = r.range(1, maxLen);
    for (uint32_t i = 0; i < n; ++i)
        s += (char)(high && r.chance(10) ? r.range(0x80, 0xff) : r.range(0x20, 0x7e));
    return s;
}

cr::Parsed randomResult(fuzz::Rng& r) {
    static const char* kVerdicts[] = {"ok", "skip", "fail"};
    cr::Parsed p;
    p.verdict = kVerdicts[r.below(3)];
    if (p.verdict != "ok" || r.chance(10)) p.error = randomText(r, 60, true);
    const uint32_t outs = r.chance(70) ? r.range(0, 4) : 0;
    for (uint32_t i = 0; i < outs; ++i)
        p.outputs.push_back(r.chance(70) ? "/tmp/cook/" + randomUuid(r) + "_t" + std::to_string(i) + ".ctex"
                                         : randomText(r, 40, true));
    const uint32_t deps = r.chance(50) ? r.range(0, 3) : 0;
    for (uint32_t i = 0; i < deps; ++i) p.deps.push_back(randomUuid(r));
    return p;
}

// Lines a worker never writes, and near misses of the ones it does.
const char* kLines[] = {
    "RESULT ok", "RESULT fail", "RESULT skip", "RESULT OK", "RESULT ok ", "RESULT",
    "RESULT  ok", "ERROR ", "ERROR", "ERROR x", "OUTPUT ", "OUTPUT", "OUTPUT /a\rb",
    "DEP ", "DEP not-a-uuid", "DEP 00000000-0000-0000-0000-000000000000",
    "DEP 0123456789ABCDEF0123456789ABCDEF", "DEP 01234567-89ab-cdef-0123-456789abcdef0",
    "VERDICT ok", "", " ", "\r", "END 1 0", "ENGINE_COOK_RESULT 1",
};

void mutate(std::string& m, fuzz::Rng& r) {
    const int edits = (int)r.range(1, 4);
    for (int e = 0; e < edits; ++e) {
        if (m.empty()) { m = kLines[r.below(sizeof kLines / sizeof *kLines)]; continue; }
        const uint32_t span = (uint32_t)m.size() - 1;
        const size_t at = r.range(0, span);
        switch (r.range(0, 7)) {
        case 0: m[at] ^= (char)(1u << r.range(0, 7)); break;
        case 1: m[at] = (char)r.range(0, 255); break;
        case 2: m.insert(at, 1, (char)r.range(0, 255)); break;
        case 3: m.erase(at, r.range(1, 8)); break;
        case 4: {   // a whole line from the list, at a line start
            const size_t ls = m.rfind('\n', at);
            const size_t pos = ls == std::string::npos ? 0 : ls + 1;
            m.insert(pos, std::string(kLines[r.below(sizeof kLines / sizeof *kLines)]) + "\n");
            break;
        }
        case 5: {   // the line at `at`, repeated or dropped
            const size_t ls = m.rfind('\n', at);
            const size_t b = ls == std::string::npos ? 0 : ls + 1;
            size_t en = m.find('\n', at);
            en = en == std::string::npos ? m.size() : en + 1;
            const std::string line = m.substr(b, en - b);
            if (r.chance(50)) m.insert(b, line); else m.erase(b, en - b);
            break;
        }
        case 6: {   // two lines swapped
            const size_t nl = m.find('\n');
            if (nl != std::string::npos && nl + 1 < m.size()) {
                const std::string first = m.substr(0, nl + 1);
                m.erase(0, nl + 1);
                const size_t nl2 = m.find('\n');
                m.insert(nl2 == std::string::npos ? m.size() : nl2 + 1, first);
            }
            break;
        }
        default: m.resize(r.range(0, (uint32_t)m.size())); break;   // cut
        }
    }
}

std::string show(const std::string& s) {
    std::string o;
    for (unsigned char c : s) {
        if (c == '\n') o += "\\n";
        else if (c < 0x20 || c >= 0x7f) { char b[8]; std::snprintf(b, sizeof b, "\\x%02x", c); o += b; }
        else o += (char)c;
    }
    return o.size() > 400 ? o.substr(0, 400) + "..." : o;
}

bool same(const cr::Parsed& a, const cr::Parsed& b) {
    return a.verdict == b.verdict && a.error == b.error && a.outputs == b.outputs && a.deps == b.deps;
}

void oneCase(uint64_t masterSeed, fuzz::Report& rep) {
    fuzz::ReproKey key;
    key.masterSeed       = masterSeed;
    key.generatorVersion = kGeneratorVersion;
    key.target           = "cook_result";
    fuzz::Rng r(fuzz::deriveSeed(masterSeed, "cook_result_fields"));
    fuzz::Rng mr(fuzz::deriveSeed(masterSeed, "cook_result_mutation"));

    const cr::Parsed written = randomResult(r);
    std::string file = cr::write(written);
    const uint32_t mode = mr.below(10);         // 0-1 intact, 2-6 bytes, 7-9 reframed
    if (mode >= 2 && mode <= 6) {
        mutate(file, mr);
    } else if (mode >= 7) {
        size_t lines = 0;
        std::string body = cr::bodyOf(written, lines);
        mutate(body, mr);
        lines = 0;
        for (char c : body) if (c == '\n') ++lines;
        file = cr::frame(body, lines);
    }

    cr::Parsed got;
    std::string err;
    const bool ok = cr::parse(file, got, err);

    if (mode < 2) {
        if (!ok) rep.fail(key, "the file as written is refused: " + err + "\n    file: " + show(file));
        else if (!same(got, written)) rep.fail(key, "the file as written reads back different fields");
        return;
    }
    if (ok && cr::write(got) != file)
        rep.fail(key, "accepted a file the worker cannot write\n    file:      " + show(file) +
                      "\n    rewritten: " + show(cr::write(got)));
    if (!ok && err.empty())
        rep.fail(key, "refused without saying why");
}

}  // namespace

int main(int argc, char** argv) {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    return fuzz::run("cook_result", argc, argv, oneCase);
}
