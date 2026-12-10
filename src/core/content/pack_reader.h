#pragma once
// ── Reading a pack (WO-128) ──────────────────────────────────────────────────
// One open pack file: its table of contents in memory, its blobs read on
// demand. Thread-safe: reads may come from any loader worker at once (each
// read opens no new handle; a mutex orders the seek and the read).
//
// open() checks the whole table before it says yes: the header, every
// entry's bounds, sorted unique paths, the TOC hash. A pack that is not right
// is refused whole, by name, so a corrupt download is one clear error and
// never a scene with some meshes missing.

#include <atomic>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <vector>

#include "core/content/pack_format.h"

namespace content {

class PackReader {
public:
    PackReader() = default;
    ~PackReader();
    PackReader(const PackReader&) = delete;
    PackReader& operator=(const PackReader&) = delete;

    bool open(const std::filesystem::path& file, std::string& why);
    // Checks a pack held in memory (the fuzz test's entry point; no file).
    bool openBytes(std::vector<uint8_t> bytes, std::string& why);

    // The entry's index, or -1.
    int find(std::string_view path) const;
    size_t size() const { return m_entries.size(); }
    std::string_view path(size_t i) const;
    const pack::Entry& entry(size_t i) const { return m_entries[i]; }

    // The entry's raw bytes, decompressed and hash-checked.
    bool read(size_t i, std::vector<uint8_t>& out, std::string& why) const;
    // Bytes [offset, offset+count) of a RAW entry, for streaming readers.
    // Returns the count read, or -1. The first range read of an entry reads
    // the whole entry through once and checks its hash (a range cannot be
    // checked alone); a corrupt entry then refuses every range, as read()
    // refuses it. Checked once per entry for the life of the reader.
    // `why` (may be null) says why on -1.
    int64_t readRange(size_t i, uint64_t offset, void* dst, uint64_t count, std::string* why = nullptr) const;

    const std::filesystem::path& file() const { return m_file; }

private:
    bool readAt(uint64_t at, void* dst, uint64_t n) const;
    bool verified(size_t i, std::string* why) const;   // readRange's once-per-entry hash check
    bool parse(uint64_t fileSize, std::string& why);

    std::filesystem::path m_file;
    std::FILE* m_fp = nullptr;
    std::vector<uint8_t> m_bytes;     // openBytes only
    mutable std::mutex m_io;
    std::string m_strings;
    std::vector<pack::Entry> m_entries;
    // Per entry: 0 not yet checked, 1 its hash matched, 2 it did not.
    std::unique_ptr<std::atomic<uint8_t>[]> m_checked;
};

}  // namespace content
