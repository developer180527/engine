// ── fuzz_pack_test — a pack is untrusted input (WO-128) ─────────────────────
//
// Everything a shipped game reads comes out of a pack, and a pack on a
// player's disk can be truncated by a failed download, damaged by a disk, or
// edited by hand. core/content/pack_reader is the parser in front of all of it.
//
// Properties, per case:
//   1. A generated pack opens, and every entry reads back exactly as written.
//   2. Mutated bytes — flipped, truncated, spliced counts and offsets — never
//      crash the reader (ASan holds the bounds), and whatever it accepts is
//      sound: every entry it reads is exactly one of the written entries, since
//      the table and each entry are hash-checked. Nothing damaged reaches a
//      parser as content.
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <string>
#include <vector>

#include "core/content/pack_reader.h"
#include "core/os/os_system.h"
#include "fuzz/fuzz.h"
#include "tools/packaging/pack_writer.h"

namespace fs = std::filesystem;
using Bytes = std::vector<uint8_t>;

namespace {

constexpr uint32_t kGeneratorVersion = 1;

fs::path tmpDir() {
    static const fs::path d = fs::temp_directory_path() / ("fuzz_pack_" + std::to_string(engine::os::processId()));
    return d;
}

Bytes readAll(const fs::path& p) {
    std::ifstream f(p, std::ios::binary);
    return Bytes(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
}

// A small pack of random entries: compressible, incompressible, empty, audio.
bool generate(fuzz::Rng& rng, std::map<std::string, Bytes>& files, Bytes& packBytes, std::string& why) {
    const fs::path dir = tmpDir() / "src";
    std::error_code ec;
    fs::remove_all(dir, ec);
    fs::create_directories(dir, ec);
    const uint32_t n = rng.range(1, 8);
    std::vector<pkg::PackInput> in;
    for (uint32_t i = 0; i < n; ++i) {
        static const char* kExt[] = {".cooked", ".wav", ".lua", ".json"};
        const std::string key = "d" + std::to_string(rng.below(3)) + "/f" + std::to_string(i) + kExt[rng.below(4)];
        Bytes b;
        const uint32_t size = rng.chance(10) ? 0 : rng.chance(15) ? rng.range(65536, 140000) : rng.range(1, 3000);
        b.resize(size);
        const bool noisy = rng.chance(50);
        for (uint32_t k = 0; k < size; ++k) b[k] = noisy ? (uint8_t)rng.below(256) : (uint8_t)("abcab"[k % 5]);
        files[key] = b;
        const fs::path src = dir / ("in" + std::to_string(i));
        std::ofstream(src, std::ios::binary).write((const char*)b.data(), (std::streamsize)b.size());
        in.push_back({key, src, pkg::isStreamedKey(key)});
    }
    const fs::path out = tmpDir() / "p.epak";
    if (!pkg::writePack(out, in, nullptr, why, 3, 1)) return false;
    packBytes = readAll(out);
    return true;
}

void mutate(fuzz::Rng& rng, Bytes& b) {
    const int edits = (int)rng.range(1, 4);
    for (int e = 0; e < edits && !b.empty(); ++e) {
        const size_t at = rng.range(0, (uint32_t)b.size() - 1);
        switch (rng.range(0, 4)) {
            case 0: b[at] = (uint8_t)rng.below(256); break;
            case 1: b.resize(at); break;
            case 2:
                if (at + 4 <= b.size()) {
                    const uint32_t v = rng.interestingU32();
                    std::memcpy(b.data() + at, &v, 4);
                }
                break;
            case 3: b.erase(b.begin() + (long)at, b.begin() + (long)std::min(b.size(), at + rng.range(1, 64))); break;
            default: b.insert(b.begin() + (long)at, rng.range(1, 32), (uint8_t)rng.below(256)); break;
        }
    }
}

void oneCase(uint64_t masterSeed, fuzz::Report& rep) {
    fuzz::ReproKey key;
    key.masterSeed = masterSeed;
    key.generatorVersion = kGeneratorVersion;
    key.target = "pack";
    fuzz::Rng gen(fuzz::deriveSeed(masterSeed, "pack_body"));
    fuzz::Rng mut(fuzz::deriveSeed(masterSeed, "pack_mutation"));

    std::map<std::string, Bytes> files;
    Bytes good;
    std::string why;
    if (!generate(gen, files, good, why)) {
        rep.fail(key, "a generated pack was not written: " + why);
        return;
    }
    // 1. Round trip.
    {
        content::PackReader r;
        if (!r.openBytes(good, why)) {
            rep.fail(key, "a generated pack was refused: " + why);
            return;
        }
        for (size_t i = 0; i < r.size(); ++i) {
            Bytes got;
            if (!r.read(i, got, why) || got != files[std::string(r.path(i))])
                rep.fail(key, "entry " + std::string(r.path(i)) + " did not read back");
        }
    }
    // 2. Mutations.
    for (int round = 0; round < 16; ++round) {
        Bytes m = good;
        mutate(mut, m);
        content::PackReader r;
        if (!r.openBytes(m, why)) continue;
        for (size_t i = 0; i < r.size(); ++i) {
            Bytes got;
            const std::string path(r.path(i));
            if (!r.read(i, got, why)) continue;
            auto it = files.find(path);
            if (it == files.end() || it->second != got)
                rep.fail(key, "a mutated pack gave entry '" + path + "' bytes that were never written");
            uint8_t buf[64];
            r.readRange(i, got.size() / 2, buf, sizeof buf);
        }
    }
}

}  // namespace

int main(int argc, char** argv) {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    const int rc = fuzz::run("pack", argc, argv, oneCase);
    std::error_code ec;
    fs::remove_all(tmpDir(), ec);
    return rc;
}
