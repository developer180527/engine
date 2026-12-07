#pragma once
// ── Writing packs (WO-128; core/content/pack_format.h) ───────────────────────
// engine_build assembles a game's content as loose files first (the closure
// rules in package_closure.h decide what ships), then planPacks splits them
// into one shared pack and one per level, and writePack writes each.
//
// Deterministic: entries sorted by path, zstd at a fixed level on one thread
// per entry, no timestamps. The same files give the same bytes on every
// machine (pack_test and the build's reproducible-packs check hold it).

#include <cstdint>
#include <filesystem>
#include <map>
#include <set>
#include <string>
#include <vector>

namespace pkg {

struct PackInput {
    std::string key;                      // the root-relative path the runtime asks for
    std::filesystem::path source;         // the loose file
    bool stream = false;                  // stored raw, for range reads (audio)
};

struct PackStats {
    size_t entries = 0, compressed = 0;
    uint64_t rawBytes = 0, storedBytes = 0;
};

// zstd level for every entry. 19 is the smallest output at a write cost
// paid once per build; decompression speed does not depend on it.
constexpr int kPackLevel = 19;

bool writePack(const std::filesystem::path& out, std::vector<PackInput> inputs, PackStats* stats,
               std::string& why, int level = kPackLevel, unsigned threads = 0);

// Whether `key` is read in ranges while playing: audio.
bool isStreamedKey(const std::string& key);

// ── Which pack each file goes in ────────────────────────────────────────────
// `levelFiles`: for each level (the cooked scene's file name), the content
// keys only it needs (its scene file, its meshes and their textures).
// `all`: every key in the content. A key two levels need, and every key no
// level claims (shaders, materials, clips, audio, scripts), goes in the shared
// pack. Pack names: "shared", "level-<scene stem>".
std::map<std::string, std::vector<std::string>> planPacks(
    const std::map<std::string, std::set<std::string>>& levelFiles, const std::set<std::string>& all);

}  // namespace pkg
