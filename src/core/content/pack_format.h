#pragma once
// ── The pack file, v2 (WO-128; docs/contracts/pack-format.md) ───────────────
// A shipped game's cooked content: one shared pack and one per level. Read by
// core/content/pack_reader (every player), written by
// tools/packaging/pack_writer (engine_build only).
//
//   [Header 64 B] [blob] [pad] [blob] ... [strings] [Entry × count]
//
// Every number little-endian. Entries are sorted by path (byte order), so a
// lookup is a binary search and two writes of the same content are the same
// bytes. A blob stored raw and at least kMapThreshold long starts on a
// kMapAlign boundary, so a reader may map it (16 KiB: Android's page size and
// Apple silicon's); others start on 16 bytes.
//
// Integrity: each entry's `hash` is XXH64 of its RAW bytes (seed 0), checked
// on every read; the header's `tocHash` is XXH64 of the strings and entries.
// A pack that fails either is refused, never half-read.
//
// v2: a Stream entry is read in ranges, so its whole-entry hash cannot be
// checked without reading all of it (a first play that read a whole track).
// Its blob is the raw bytes followed by one XXH64 per kStreamBlock of them
// (the last block short), so a range checks only the blocks it touches.

#include <cstdint>
#include <string_view>

namespace content::pack {

constexpr uint32_t kMagic   = 0x4B415045;   // "EPAK"
constexpr uint32_t kVersion = 2;

constexpr uint64_t kMapAlign     = 16384;
constexpr uint64_t kBlobAlign    = 16;
constexpr uint64_t kMapThreshold = 64 * 1024;
constexpr uint64_t kStreamBlock  = 64 * 1024;   // a Stream entry's hashed block

// The block-hash table after a Stream entry's raw bytes.
constexpr uint64_t streamBlocks(uint64_t rawSize) { return (rawSize + kStreamBlock - 1) / kStreamBlock; }
constexpr uint64_t streamTableBytes(uint64_t rawSize) { return streamBlocks(rawSize) * 8; }

// A reader's refusals: what no honest writer produces, bounded so a hostile
// pack costs nothing to reject.
constexpr uint32_t kMaxEntries    = 1u << 20;
constexpr uint32_t kMaxPathBytes  = 1024;
constexpr uint64_t kMaxEntryBytes = 1ull << 34;   // 16 GiB raw

// A path the runtime can ask for: what the mount makes of a file under the
// root (relative, lexically normal, '/'-separated). Non-empty segments, none
// "." or "..", no '\\' or NUL. "level..2.cooked" is a name, not a climb.
inline bool validKey(std::string_view k) {
    if (k.empty() || k.size() > kMaxPathBytes) return false;
    size_t start = 0;
    for (;;) {
        const size_t end = k.find('/', start);
        const std::string_view seg = k.substr(start, end == std::string_view::npos ? k.npos : end - start);
        if (seg.empty() || seg == "." || seg == "..") return false;
        for (char c : seg)
            if (c == '\\' || c == '\0') return false;
        if (end == std::string_view::npos) return true;
        start = end + 1;
    }
}

enum Codec : uint32_t { Raw = 0, Zstd = 1 };
enum EntryFlags : uint32_t {
    Stream = 1u << 0,   // read in ranges while playing (audio): raw, then its block hashes
};

#pragma pack(push, 1)
struct Header {
    uint32_t magic;
    uint32_t version;
    uint32_t entryCount;
    uint32_t flags;          // 0 in v1
    uint64_t stringsOffset;
    uint64_t stringsSize;
    uint64_t entriesOffset;  // entryCount × sizeof(Entry)
    uint64_t tocHash;        // XXH64(strings ‖ entries)
    uint64_t reserved[2];    // 0
};
struct Entry {
    uint32_t pathOffset;     // into strings; not NUL-terminated
    uint32_t pathSize;
    uint64_t offset;         // of the blob, from the start of the file
    uint64_t storedSize;     // a Stream entry: rawSize + streamTableBytes(rawSize)
    uint64_t rawSize;
    uint32_t codec;
    uint32_t flags;
    uint64_t hash;           // XXH64(raw bytes)
};
#pragma pack(pop)
static_assert(sizeof(Header) == 64, "pack header is 64 bytes");
static_assert(sizeof(Entry) == 48, "pack entry is 48 bytes");

}  // namespace content::pack
