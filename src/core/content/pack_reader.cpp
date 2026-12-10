#include "core/content/pack_reader.h"
#include "core/os_family.h"

#include <algorithm>
#include <cstring>

#include <zstd.h>
#include "common/xxhash.h"   // zstd's, ZSTD_-prefixed

namespace content {

bool seek64(std::FILE* f, uint64_t at) {
#if defined(_WIN32)
    return _fseeki64(f, (long long)at, SEEK_SET) == 0;
#elif ENGINE_OS_POSIX
    return fseeko(f, (off_t)at, SEEK_SET) == 0;
#else
#error "port: a 64-bit seek for this OS"
#endif
}

PackReader::~PackReader() {
    if (m_fp) std::fclose(m_fp);
}

bool PackReader::readAt(uint64_t at, void* dst, uint64_t n) const {
    if (!m_fp) {
        if (at > m_bytes.size() || n > m_bytes.size() - at) return false;
        if (n) std::memcpy(dst, m_bytes.data() + at, (size_t)n);
        return true;
    }
    std::lock_guard<std::mutex> lk(m_io);
    return seek64(m_fp, at) && (n == 0 || std::fread(dst, 1, (size_t)n, m_fp) == n);
}

bool PackReader::open(const std::filesystem::path& file, std::string& why) {
    m_file = file;
    std::error_code ec;
    const uint64_t size = (uint64_t)std::filesystem::file_size(file, ec);
    if (ec) { why = file.string() + ": cannot be read"; return false; }
#if defined(_WIN32)
    m_fp = _wfopen(file.c_str(), L"rb");
#elif ENGINE_OS_POSIX
    m_fp = std::fopen(file.c_str(), "rb");
#else
#error "port: open a file by its native path on this OS"
#endif
    if (!m_fp) { why = file.string() + ": cannot be opened"; return false; }
    if (!parse(size, why)) {
        why = file.string() + ": " + why;
        std::fclose(m_fp);
        m_fp = nullptr;
        return false;
    }
    return true;
}

bool PackReader::openBytes(std::vector<uint8_t> bytes, std::string& why) {
    m_bytes = std::move(bytes);
    return parse(m_bytes.size(), why);
}

bool PackReader::parse(uint64_t fileSize, std::string& why) {
    using namespace pack;
    Header h{};
    if (fileSize < sizeof h || !readAt(0, &h, sizeof h)) { why = "not a pack (too short)"; return false; }
    if (h.magic != kMagic) { why = "not a pack (bad magic)"; return false; }
    if (h.version != kVersion) {
        why = "pack format " + std::to_string(h.version) + ", this engine reads " + std::to_string(kVersion);
        return false;
    }
    if (h.flags != 0 || h.reserved[0] || h.reserved[1]) { why = "pack header has unknown flags"; return false; }
    if (h.entryCount > kMaxEntries) { why = "pack claims too many entries"; return false; }
    const uint64_t entriesBytes = (uint64_t)h.entryCount * sizeof(Entry);
    if (h.stringsOffset < sizeof h || h.stringsOffset > fileSize || h.stringsSize > fileSize - h.stringsOffset ||
        h.entriesOffset < sizeof h || h.entriesOffset > fileSize || entriesBytes > fileSize - h.entriesOffset) {
        why = "pack table is outside the file";
        return false;
    }
    m_strings.resize((size_t)h.stringsSize);
    m_entries.resize(h.entryCount);
    m_blocks.clear();
    m_blocks.resize(h.entryCount);
    if (!readAt(h.stringsOffset, m_strings.data(), h.stringsSize) ||
        !readAt(h.entriesOffset, m_entries.data(), entriesBytes)) {
        why = "pack table cannot be read";
        return false;
    }
    XXH64_state_t* st = XXH64_createState();
    if (!st) { why = "no memory to check the pack table"; return false; }
    XXH64_reset(st, 0);
    XXH64_update(st, m_strings.data(), m_strings.size());
    XXH64_update(st, m_entries.data(), (size_t)entriesBytes);
    const uint64_t toc = XXH64_digest(st);
    XXH64_freeState(st);
    if (toc != h.tocHash) { why = "pack table is corrupt (hash mismatch)"; return false; }

    for (size_t i = 0; i < m_entries.size(); ++i) {
        const Entry& e = m_entries[i];
        if (e.pathSize == 0 || e.pathSize > kMaxPathBytes || e.pathOffset > m_strings.size() ||
            e.pathSize > m_strings.size() - e.pathOffset) {
            why = "pack entry " + std::to_string(i) + " has a bad path";
            return false;
        }
        if (!validKey(path(i))) { why = "pack entry " + std::to_string(i) + " has a path no runtime asks for"; return false; }
        if (e.codec != Raw && e.codec != Zstd) { why = "pack entry " + std::string(path(i)) + ": unknown codec"; return false; }
        const uint64_t rawStored = e.rawSize + ((e.flags & Stream) ? streamTableBytes(e.rawSize) : 0);
        if (e.rawSize > kMaxEntryBytes || e.offset > fileSize || e.storedSize > fileSize - e.offset ||
            (e.codec == Raw && e.storedSize != rawStored)) {
            why = "pack entry " + std::string(path(i)) + " is outside the file";
            return false;
        }
        if ((e.flags & Stream) && e.codec != Raw) { why = "pack entry " + std::string(path(i)) + ": a stream must be raw"; return false; }
        if (i > 0 && !(path(i - 1) < path(i))) { why = "pack entries are not sorted unique paths"; return false; }
    }
    return true;
}

std::string_view PackReader::path(size_t i) const {
    const pack::Entry& e = m_entries[i];
    return std::string_view(m_strings).substr(e.pathOffset, e.pathSize);
}

int PackReader::find(std::string_view p) const {
    size_t lo = 0, hi = m_entries.size();
    while (lo < hi) {
        const size_t mid = (lo + hi) / 2;
        const std::string_view m = path(mid);
        if (m == p) return (int)mid;
        if (m < p) lo = mid + 1; else hi = mid;
    }
    return -1;
}

bool PackReader::read(size_t i, std::vector<uint8_t>& out, std::string& why) const {
    const pack::Entry& e = m_entries[i];
    out.clear();
    try {
        if (e.codec == pack::Raw) {
            out.resize((size_t)e.rawSize);
            if (!readAt(e.offset, out.data(), e.rawSize)) { why = "cannot read " + std::string(path(i)); return false; }
        } else {
            std::vector<uint8_t> stored((size_t)e.storedSize);
            if (!readAt(e.offset, stored.data(), e.storedSize)) { why = "cannot read " + std::string(path(i)); return false; }
            // The frame must say the size the table says: a frame that claims
            // more is refused before anything is allocated for it.
            const unsigned long long claim = ZSTD_getFrameContentSize(stored.data(), stored.size());
            if (claim != e.rawSize) { why = std::string(path(i)) + ": compressed size disagrees with the table"; return false; }
            out.resize((size_t)e.rawSize);
            const size_t got = ZSTD_decompress(out.data(), out.size(), stored.data(), stored.size());
            if (ZSTD_isError(got) || got != e.rawSize) {
                why = std::string(path(i)) + ": does not decompress";
                out.clear();
                return false;
            }
        }
    } catch (const std::bad_alloc&) {
        why = std::string(path(i)) + ": no memory for " + std::to_string(e.rawSize) + " bytes";
        out.clear();
        return false;
    }
    if (XXH64(out.data(), out.size(), 0) != e.hash) {
        why = std::string(path(i)) + ": content is corrupt (hash mismatch)";
        out.clear();
        return false;
    }
    return true;
}

std::atomic<uint8_t>* PackReader::blockStates(size_t i) const {
    std::lock_guard<std::mutex> lk(m_blocksMu);
    if (!m_blocks[i]) {
        const uint64_t n = pack::streamBlocks(m_entries[i].rawSize);
        try {
            m_blocks[i].reset(new std::atomic<uint8_t>[(size_t)n]());
        } catch (const std::bad_alloc&) {
            return nullptr;
        }
    }
    return m_blocks[i].get();
}

int64_t PackReader::readRange(size_t i, uint64_t offset, void* dst, uint64_t count, std::string* why) const {
    using namespace pack;
    const Entry& e = m_entries[i];
    if (!(e.flags & Stream) || offset > e.rawSize) {
        if (why) *why = std::string(path(i)) + ": a range of an entry not stored for streaming, or past its end";
        return -1;
    }
    const uint64_t n = std::min(count, e.rawSize - offset);
    if (n == 0) return 0;
    std::atomic<uint8_t>* state = blockStates(i);
    if (!state) {
        if (why) *why = std::string(path(i)) + ": no memory for its block checks";
        return -1;
    }
    auto* out = static_cast<uint8_t*>(dst);
    std::vector<uint8_t> block;   // a block read to check it, then copied from
    for (uint64_t at = offset; at < offset + n;) {
        const uint64_t b = at / kStreamBlock, start = b * kStreamBlock;
        const uint64_t len = std::min(kStreamBlock, e.rawSize - start);
        const uint64_t take = std::min(offset + n, start + len) - at;
        const uint8_t was = state[b].load(std::memory_order_acquire);
        if (was == 1) {
            if (!readAt(e.offset + at, out + (at - offset), take)) {
                if (why) *why = "cannot read " + std::string(path(i));
                return -1;
            }
        } else if (was == 0) {
            // Two threads may both check a block first; they agree.
            uint8_t le[8];
            try {
                block.resize((size_t)len);
            } catch (const std::bad_alloc&) {
                if (why) *why = std::string(path(i)) + ": no memory for a block";
                return -1;
            }
            if (!readAt(e.offset + start, block.data(), len) || !readAt(e.offset + e.rawSize + b * 8, le, 8)) {
                if (why) *why = "cannot read " + std::string(path(i));   // unread: asked again next time
                return -1;
            }
            uint64_t want = 0;
            for (int k = 0; k < 8; ++k) want |= (uint64_t)le[k] << (8 * k);
            const bool ok = XXH64(block.data(), (size_t)len, 0) == want;
            state[b].store(ok ? 1 : 2, std::memory_order_release);
            if (!ok) {
                if (why) *why = std::string(path(i)) + ": content is corrupt (block hash mismatch)";
                return -1;
            }
            std::memcpy(out + (at - offset), block.data() + (at - start), (size_t)take);
        } else {
            if (why) *why = std::string(path(i)) + ": content is corrupt (block hash mismatch)";
            return -1;
        }
        at += take;
    }
    return (int64_t)n;
}

}  // namespace content
