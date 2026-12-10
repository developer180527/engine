// ── pack_test — a shipped game's content, in packs (WO-128) ─────────────────
//
// A pack (.epak, core/content/pack_format.h) is what a shipped game reads all
// its content from. The properties that matter, each held here:
//   * what goes in comes out, byte for byte, by the path the runtime asks for;
//   * two builds of one project give byte-identical packs (a patch is a diff,
//     and a store's delta update only works when nothing moved);
//   * a damaged pack is refused when opened, and a damaged entry when read,
//     never handed to a parser as if it were content;
//   * large raw entries are aligned so they can be mapped; audio is stored raw
//     so it streams by range;
//   * the plan: an asset two levels use goes to the shared pack.
// fuzz_pack_test mutates packs at random; this test holds the named cases.
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <set>
#include <string>
#include <vector>

#include "core/content/pack_format.h"
#include "core/content/pack_reader.h"
#include "core/os/os_system.h"
#include "tools/packaging/pack_writer.h"

static int g_failures = 0;
#define CHECK(cond, ...) do {                                          \
    if (!(cond)) { std::printf("  FAIL  " __VA_ARGS__);                \
                   std::printf("\n"); ++g_failures; }                  \
    else { std::printf("  ok    " __VA_ARGS__); std::printf("\n"); }   \
} while (0)

namespace fs = std::filesystem;
using Bytes = std::vector<uint8_t>;

static fs::path g_tmp;

static void writeFile(const fs::path& p, const Bytes& b) {
    fs::create_directories(p.parent_path());
    std::ofstream f(p, std::ios::binary);
    f.write((const char*)b.data(), (std::streamsize)b.size());
}
static Bytes readFile(const fs::path& p) {
    std::ifstream f(p, std::ios::binary);
    return Bytes(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
}

// Content of every shape the writer treats differently.
struct Fixture {
    std::map<std::string, Bytes> files;   // key -> bytes
    std::vector<pkg::PackInput> inputs;
};
static Fixture fixture() {
    Fixture fx;
    uint64_t x = 12345;
    auto rnd = [&] { x ^= x << 13; x ^= x >> 7; x ^= x << 17; return (uint8_t)x; };
    Bytes text;
    for (int i = 0; i < 4000; ++i) {
        const char* s = "the quick brown fox jumps over the lazy dog ";
        text.insert(text.end(), s, s + std::strlen(s));
    }
    Bytes noise(200000);
    for (auto& b : noise) b = rnd();
    Bytes bigText(300000);
    for (size_t i = 0; i < bigText.size(); ++i) bigText[i] = (uint8_t)("abcdefgh"[i % 8]);
    Bytes wav(150000);
    for (auto& b : wav) b = rnd();
    fx.files[".cache/scenes/main.cooked"] = text;           // compresses well
    fx.files[".cache/meshs/noise.cooked"] = noise;          // does not: stored raw, >= 64 KiB, aligned
    fx.files[".cache/meshs/big.cooked"] = bigText;          // large and compressible
    fx.files["assets/audio/theme.wav"] = wav;               // audio: raw, streamable
    fx.files["input.json"] = Bytes{'{', '}'};               // tiny
    fx.files["assets/empty.lua"] = Bytes{};                 // empty
    fx.files["assets/naïve/ünïcode.lua"] = Bytes{'-', '-'};  // UTF-8 key
    for (const auto& [k, b] : fx.files) {
        const fs::path src = g_tmp / "src" / fs::path(std::u8string(k.begin(), k.end()));
        writeFile(src, b);
        fx.inputs.push_back({k, src, pkg::isStreamedKey(k)});
    }
    return fx;
}

static void roundTrip() {
    std::printf("-- what goes in comes out --\n");
    Fixture fx = fixture();
    const fs::path out = g_tmp / "a.epak";
    pkg::PackStats st;
    std::string why;
    CHECK(pkg::writePack(out, fx.inputs, &st, why), "a pack is written (%s)", why.c_str());
    CHECK(st.entries == fx.files.size() && st.compressed >= 2 && st.storedBytes < st.rawBytes,
          "%zu entries, %zu compressed, %llu -> %llu bytes", st.entries, st.compressed,
          (unsigned long long)st.rawBytes, (unsigned long long)st.storedBytes);
    CHECK(!fs::exists(fs::path(out).concat(".part")), "no .part file is left behind");

    content::PackReader r;
    CHECK(r.open(out, why), "it opens (%s)", why.c_str());
    CHECK(r.size() == fx.files.size(), "it lists every entry");
    bool all = true, sorted = true;
    for (size_t i = 0; i < r.size(); ++i) {
        if (i && !(r.path(i - 1) < r.path(i))) sorted = false;
        Bytes got;
        const std::string key(r.path(i));
        if (!r.read(i, got, why) || got != fx.files[key]) {
            all = false;
            std::printf("        entry %s differs (%s)\n", key.c_str(), why.c_str());
        }
    }
    CHECK(all, "every entry reads back byte for byte");
    CHECK(sorted, "entries are sorted by path");
    CHECK(r.find("input.json") >= 0 && r.find("assets/naïve/ünïcode.lua") >= 0 && r.find("nope") < 0 &&
              r.find("") < 0,
          "find() by the runtime's path, UTF-8 included");

    const int noise = r.find(".cache/meshs/noise.cooked");
    const int wav = r.find("assets/audio/theme.wav");
    CHECK(noise >= 0 && r.entry((size_t)noise).codec == (uint32_t)content::pack::Raw &&
              r.entry((size_t)noise).offset % content::pack::kMapAlign == 0,
          "incompressible data is stored raw, at a mappable %u-byte boundary", (unsigned)content::pack::kMapAlign);
    CHECK(wav >= 0 && r.entry((size_t)wav).codec == (uint32_t)content::pack::Raw &&
              (r.entry((size_t)wav).flags & content::pack::Stream),
          "audio is stored raw and flagged for streaming");
    if (wav >= 0) {
        uint8_t buf[1000];
        const Bytes& src = fx.files["assets/audio/theme.wav"];
        CHECK(r.readRange((size_t)wav, 70000, buf, sizeof buf) == (int64_t)sizeof buf &&
                  std::memcmp(buf, src.data() + 70000, sizeof buf) == 0,
              "a range of a raw entry reads without the rest (streaming)");
        CHECK(r.readRange((size_t)wav, src.size() - 10, buf, sizeof buf) == 10, "a range past the end is cut short");
    }
    const int big = r.find(".cache/meshs/big.cooked");
    uint8_t one;
    CHECK(big >= 0 && r.readRange((size_t)big, 0, &one, 1) < 0, "a compressed entry has no range reads");
}

static void reproducible() {
    std::printf("-- two builds, one pack --\n");
    Fixture fx = fixture();
    std::string why;
    std::vector<pkg::PackInput> reversed(fx.inputs.rbegin(), fx.inputs.rend());
    const bool a = pkg::writePack(g_tmp / "r1.epak", fx.inputs, nullptr, why, pkg::kPackLevel, 1);
    const bool b = pkg::writePack(g_tmp / "r2.epak", reversed, nullptr, why, pkg::kPackLevel, 8);
    CHECK(a && b && readFile(g_tmp / "r1.epak") == readFile(g_tmp / "r2.epak"),
          "inputs in another order, on 1 thread and on 8: byte-identical packs");
    // A new modification time changes nothing: only content and paths count.
    fs::last_write_time(fx.inputs[0].source, fs::file_time_type::clock::now() - std::chrono::hours(48));
    CHECK(pkg::writePack(g_tmp / "r3.epak", fx.inputs, nullptr, why) &&
              readFile(g_tmp / "r1.epak") == readFile(g_tmp / "r3.epak"),
          "a touched source file gives the same pack");
}

static void refusals() {
    std::printf("-- the writer refuses what the runtime could not ask for --\n");
    Fixture fx = fixture();
    std::string why;
    for (const char* bad : {"/abs/path", "../up", "a/../b", "a//b", "a\\b", "", "./a", "a/"}) {
        auto in = fx.inputs;
        in[0].key = bad;
        CHECK(!pkg::writePack(g_tmp / "bad.epak", in, nullptr, why), "the key \"%s\" is refused (%s)", bad, why.c_str());
    }
    {
        auto in = fx.inputs;
        in[0].key = "levels/level..2.cooked";
        CHECK(pkg::writePack(g_tmp / "ok.epak", in, nullptr, why), "\"level..2.cooked\" is a name, not a climb (%s)",
              why.c_str());
    }
    auto twice = fx.inputs;
    twice.push_back(twice[0]);
    CHECK(!pkg::writePack(g_tmp / "bad.epak", twice, nullptr, why) && why.find("twice") != std::string::npos,
          "one key twice is refused (%s)", why.c_str());
    auto missing = fx.inputs;
    missing[0].source = g_tmp / "no-such-file";
    CHECK(!pkg::writePack(g_tmp / "bad.epak", missing, nullptr, why), "a missing source is refused (%s)", why.c_str());
    CHECK(!fs::exists(g_tmp / "bad.epak"), "a refused pack leaves no file");
}

static void damage() {
    std::printf("-- a damaged pack is refused, never parsed as content --\n");
    Fixture fx = fixture();
    std::string why;
    pkg::writePack(g_tmp / "d.epak", fx.inputs, nullptr, why);
    const Bytes good = readFile(g_tmp / "d.epak");
    content::pack::Header h;
    std::memcpy(&h, good.data(), sizeof h);

    auto opens = [&](Bytes b) {
        content::PackReader r;
        std::string w;
        return r.openBytes(std::move(b), w);
    };
    CHECK(opens(good), "the undamaged pack opens from memory");
    Bytes b = good; b[0] ^= 0xff;
    CHECK(!opens(b), "a wrong magic is refused");
    b = good; b[4] = 99;
    CHECK(!opens(b), "a newer version is refused");
    b = good; b[h.entriesOffset + 3] ^= 0x01;
    CHECK(!opens(b), "one flipped bit in the table of contents is refused (its hash)");
    b = good; b[h.stringsOffset + 2] ^= 0x20;
    CHECK(!opens(b), "one flipped bit in a path is refused (its hash)");
    b = good; b.resize(b.size() / 2);
    CHECK(!opens(b), "a truncated pack is refused");
    CHECK(!opens(Bytes(10, 0)) && !opens(Bytes{}), "a file too small to be a pack is refused");

    // A flipped byte in an entry's data opens (the table is intact) and fails
    // when that entry is read.
    content::PackReader probe;
    probe.openBytes(good, why);
    const int i = probe.find(".cache/scenes/main.cooked");
    b = good;
    b[probe.entry((size_t)i).offset + probe.entry((size_t)i).storedSize / 2] ^= 0x10;
    content::PackReader r;
    Bytes out;
    CHECK(r.openBytes(b, why) && !r.read((size_t)i, out, why), "a damaged entry is refused when read (%s)", why.c_str());
    const int j = probe.find(".cache/meshs/noise.cooked");
    b = good;
    b[probe.entry((size_t)j).offset + 7] ^= 0x10;
    content::PackReader r2;
    CHECK(r2.openBytes(b, why) && !r2.read((size_t)j, out, why), "a damaged raw entry is refused when read");
    // A streamed entry is checked by block: damage refuses every range that
    // touches its block, and costs nothing to ranges that do not (a first
    // play once read the whole track to check it).
    const int k = probe.find("assets/audio/theme.wav");
    const content::pack::Entry& ke = probe.entry((size_t)k);
    CHECK(ke.storedSize == ke.rawSize + content::pack::streamTableBytes(ke.rawSize),
          "a streamed entry carries a hash per %u-byte block", (unsigned)content::pack::kStreamBlock);
    b = good;
    b[ke.offset + 140000] ^= 0x10;   // block 2
    content::PackReader r3;
    uint8_t buf[100];
    std::string rangeWhy;
    CHECK(r3.openBytes(b, why) && r3.readRange((size_t)k, 0, buf, sizeof buf, &rangeWhy) == (int64_t)sizeof buf,
          "a damaged streamed entry still reads a range far from the damage (%s)", rangeWhy.c_str());
    CHECK(r3.readRange((size_t)k, 140000 - 50, buf, sizeof buf, &rangeWhy) < 0 &&
              rangeWhy.find("corrupt") != std::string::npos,
          "a range over the damage is refused (%s)", rangeWhy.c_str());
    CHECK(r3.readRange((size_t)k, 2 * content::pack::kStreamBlock + 10, buf, sizeof buf) < 0,
          "and every range in that block after it");
    CHECK(r3.readRange((size_t)k, 0, buf, sizeof buf) == (int64_t)sizeof buf, "the good block stays readable");
    // A damaged block hash refuses its block, as damaged data does.
    b = good;
    b[ke.offset + ke.rawSize + 8] ^= 0x01;   // block 1's hash
    content::PackReader r4;
    CHECK(r4.openBytes(b, why) && r4.readRange((size_t)k, content::pack::kStreamBlock + 5, buf, sizeof buf) < 0,
          "a damaged block hash refuses its block");
    // A range across blocks reads them both, byte for byte.
    content::PackReader r5;
    std::vector<uint8_t> across(300);
    CHECK(r5.openBytes(good, why) &&
              r5.readRange((size_t)k, content::pack::kStreamBlock - 150, across.data(), across.size()) == 300,
          "a range across two blocks reads");
    Bytes whole;
    CHECK(r5.read((size_t)k, whole, why) && whole.size() == ke.rawSize &&
              std::memcmp(across.data(), whole.data() + content::pack::kStreamBlock - 150, 300) == 0,
          "...and matches the whole entry read (which is the raw bytes, not the table)");
}

// A worker that throws: a packaging failure, never std::terminate (the review
// of 1d8e52f).
static void workers() {
    std::printf("-- the writer's threads --\n");
    Fixture fx = fixture();
#if defined(__SANITIZE_ADDRESS__)
#  define PACK_TEST_ASAN 1
#elif defined(__has_feature)
#  if __has_feature(address_sanitizer)
#    define PACK_TEST_ASAN 1
#  endif
#endif
#ifdef PACK_TEST_ASAN
    (void)fx;
    std::printf("  skip  ASan aborts on an allocation past its maximum instead of throwing\n");
    return;
#endif
    std::vector<pkg::PackInput> in = fx.inputs;
    // 256 TiB that take no disk (sparse): reading it into memory throws in the
    // worker, which ended the process before.
    const fs::path huge = g_tmp / "huge.bin";
    writeFile(huge, Bytes{});
    std::error_code ec;
    fs::resize_file(huge, uint64_t(1) << 48, ec);
    if (ec) {
        std::printf("  skip  no sparse file here: %s\n", ec.message().c_str());
        return;
    }
    in.push_back({"assets/huge.bin", huge, false});
    std::string why;
    CHECK(!pkg::writePack(g_tmp / "w.epak", in, nullptr, why) && why.find("huge.bin") != std::string::npos,
          "a worker that throws (no memory for an input): refused by name, the build lives (%s)", why.c_str());
    fs::remove(huge, ec);
}

static void plan() {
    std::printf("-- one shared pack, one per level --\n");
    const std::set<std::string> all = {"a.mesh", "b.mesh", "shared.mesh", "scene1", "scene2", "input.json"};
    const std::map<std::string, std::set<std::string>> levels = {
        {"forest", {"scene1", "a.mesh", "shared.mesh"}},
        {"cave", {"scene2", "b.mesh", "shared.mesh", "not-in-all"}}};
    const auto p = pkg::planPacks(levels, all);
    auto has = [&](const char* pack, const char* key) {
        auto it = p.find(pack);
        return it != p.end() && std::find(it->second.begin(), it->second.end(), key) != it->second.end();
    };
    CHECK(has("level-forest", "a.mesh") && has("level-forest", "scene1"), "what only one level uses goes to its pack");
    CHECK(has("level-cave", "b.mesh") && has("level-cave", "scene2"), "...for every level");
    CHECK(has("shared", "shared.mesh"), "what two levels use goes to the shared pack");
    CHECK(has("shared", "input.json"), "what no level uses goes to the shared pack");
    size_t placed = 0;
    for (const auto& [_, keys] : p) placed += keys.size();
    CHECK(placed == all.size() && !has("level-cave", "not-in-all"), "every key once, and nothing that was not asked for");
}

int main() {
    g_tmp = fs::temp_directory_path() / ("pack_test_" + std::to_string(engine::os::processId()));
    fs::remove_all(g_tmp);
    fs::create_directories(g_tmp);
    roundTrip();
    reproducible();
    refusals();
    damage();
    workers();
    plan();
    std::error_code ec;
    fs::remove_all(g_tmp, ec);
    if (g_failures) {
        std::printf("\npack_test: %d check(s) FAILED\n", g_failures);
        return 1;
    }
    std::printf("\npack_test: all checks passed\n");
    return 0;
}
