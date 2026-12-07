#pragma once
// ── Where a package's parts go, and the files the OS reads (WO-127, WO-129) ──
// Pure functions over a resolved Target: no tool runs here, so each is held by
// build_layout_test. engine_build's stage, sign, package and verify stages use
// them.

#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

#include "tools/packaging/platform_profile.h"

namespace pkg {

// The finished, runnable layout of one target under <dist>/<platform>/.
struct Layout {
    std::filesystem::path root;          // TheGame.app, or the game's folder
    std::filesystem::path executable;    // the player, renamed to the game
    std::filesystem::path libraries;     // kits (and any shared library)
    std::filesystem::path content;       // project.json, packs/
    std::filesystem::path metadata;      // Info.plist (apple-bundle), else empty
};
// `outDir` is <dist>/<platform>. False for a layout step this build does not
// implement (xcode-project, gradle-project): refused at preflight by name.
bool layoutFor(const Target& t, const BuildSettings& s, const std::filesystem::path& outDir, Layout& out,
               std::string& why);
// The layout steps engine_build implements.
bool layoutImplemented(const std::string& step);

// A kit's module path in the shipped project.json: from the content folder to
// the library, '/'-separated ("../Frameworks/libgame.dylib").
std::string kitModulePath(const Layout& l, const std::string& libraryFileName);

// Info.plist for an apple-bundle (macOS): identity, version, the min OS, the
// executable, high-resolution and game category, the icon when there is one.
// `build` is CFBundleVersion: a number that only grows (the store's rule).
std::string infoPlist(const Target& t, const BuildSettings& s, const std::string& build, bool hasIcon);

// "TheGame-1.2.0-macos-arm64.dmg"
std::string packageFileName(const Target& t, const BuildSettings& s, const std::string& ext);

// verify's binary checks, on bytes (build-pipeline.md §3). Each returns "" when
// the binary passes, else why not, naming `name`.
//   minos-matches: no slice of a Mach-O needs a newer OS than `minOs`, and when
//   `archs` is not empty, each of them is a slice. Bytes that are not Mach-O
//   pass (data files sit beside code).
std::string checkMachO(const std::vector<uint8_t>& bytes, const std::string& name, const OsVersion& minOs,
                       const std::vector<std::string>& archs);
//   max-glibc: no GLIBC_ symbol version above `floor` ("glibc-2.31"). `found`
//   gets the highest one ("" when the file is not ELF or names none).
std::string checkGlibc(const std::vector<uint8_t>& bytes, const std::string& name, const OsVersion& floor,
                       std::string& found);

// Every regular file under `dir` with its size and a content hash, sorted by
// path: two calls equal means nothing under `dir` changed (verify's
// bundle-unchanged-after-run, and the reproducible-packs check).
struct TreeEntry { std::string path; uint64_t size = 0, hash = 0; };
std::vector<TreeEntry> treeDigest(const std::filesystem::path& dir);
// The first difference between two digests, or "" when equal.
std::string treeDifference(const std::vector<TreeEntry>& before, const std::vector<TreeEntry>& after);

// XXH64 of a whole file (0 and false when unreadable).
bool fileHash(const std::filesystem::path& file, uint64_t& out);

// XXH64 over a sequence of values: the keys engine_build's incremental stages
// compare with the last build's. A string is added with its terminator, so
// "ab"+"c" and "a"+"bc" differ.
class Digest {
public:
    Digest();
    ~Digest();
    Digest(const Digest&) = delete;
    Digest& operator=(const Digest&) = delete;
    Digest& add(const void* data, size_t size);
    Digest& add(const std::string& s) { return add(s.c_str(), s.size() + 1); }
    Digest& add(uint64_t v) { return add(&v, sizeof v); }
    uint64_t value() const;
    std::string hex() const;   // 16 lowercase hex digits
private:
    void* m_state;
};

}  // namespace pkg
