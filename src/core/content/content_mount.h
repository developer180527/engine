#pragma once
// ── The content mount: every runtime read goes through here (WO-128) ─────────
// docs/architecture/build-pipeline.md §6. The engine keeps building absolute
// paths the way it always has (<project>/.cache/meshs/<id>.cooked); the mount
// decides where the bytes come from:
//   - a path under the mounted root that a pack holds (by its root-relative
//     path, '/'-separated): the pack;
//   - anything else: the disk, as before.
// A development project has no packs, so it reads exactly as it did. A
// shipped game's root is its content folder (Contents/Resources in a Mac
// bundle) with the packs in <root>/packs/ and project.json beside them.
//
// Mounted once, at boot, before any loader runs; read from any thread after.

#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace content {

class PackReader;

constexpr const char* kPackDir = "packs";
constexpr const char* kPackExt = ".epak";

// Where a streaming reader finds an entry's bytes.
struct Located {
    std::filesystem::path disk;            // a loose file; empty when packed
    const PackReader*     pack = nullptr;  // the pack, when packed
    size_t                index = 0;
    uint64_t              size = 0;
};

class Mount {
public:
    Mount();
    ~Mount();

    // Mounts `root`: every <root>/packs/*.epak, checked whole. False (and
    // nothing mounted) when a pack is refused or two packs hold one path.
    bool mountRoot(const std::filesystem::path& root, std::string& why);
    void clear();

    const std::filesystem::path& root() const { return m_root; }
    bool packed() const { return !m_packs.empty(); }
    size_t packCount() const { return m_packs.size(); }

    bool read(const std::filesystem::path& p, std::vector<uint8_t>& out, std::string* why = nullptr) const;
    bool readText(const std::filesystem::path& p, std::string& out, std::string* why = nullptr) const;
    bool exists(const std::filesystem::path& p) const;
    // The files directly in `dir` (packed and loose), as absolute paths,
    // sorted; `ext` filters by extension ("" for all), case-sensitively.
    std::vector<std::filesystem::path> list(const std::filesystem::path& dir, std::string_view ext = {}) const;

    // For readers that stream (audio): a packed entry must be stored raw.
    bool locate(const std::filesystem::path& p, Located& out) const;
    int64_t readRange(const Located& at, uint64_t offset, void* dst, uint64_t count) const;

private:
    // The root-relative, '/'-separated key, or false when `p` is not under root.
    bool keyOf(const std::filesystem::path& p, std::string& key) const;
    struct Ref { const PackReader* pack; size_t index; };
    const Ref* findKey(const std::string& key) const;

    std::filesystem::path m_root;
    std::vector<std::unique_ptr<PackReader>> m_packs;
    std::unordered_map<std::string, Ref> m_index;
};

// The process's mount. A game is one process with one content root.
Mount& mount();

// One owner's share of mount(). An engine and its runtime each hold one, and
// the packs are let go when the last owner releases: an engine that stopped
// holds no file (Windows refuses to delete one), and never unmounts the game
// another engine, or its own next start, still reads (BUG-0304). take() the
// root already mounted shares it; another root replaces it, as there is one
// content root a process. Main thread, like mountRoot.
class MountHold {
public:
    MountHold();
    ~MountHold() { release(); }
    MountHold(const MountHold&) = delete;
    MountHold& operator=(const MountHold&) = delete;
    bool take(const std::filesystem::path& root, std::string& why);
    void release();

private:
    bool m_held = false;
};

// Assetlib's file reads, routed through mount() (core/content wires this at
// boot, so a cooked scene, mesh, texture or shader comes out of a pack).
void installAssetlibReader();

}  // namespace content
