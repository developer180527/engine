#include "tools/packaging/pack_writer.h"

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstring>
#include <exception>
#include <fstream>
#include <thread>

#include <zstd.h>
#include "common/xxhash.h"   // zstd's, ZSTD_-prefixed

#include "core/content/pack_format.h"

namespace fs = std::filesystem;

namespace pkg {

bool isStreamedKey(const std::string& key) {
    std::string ext = fs::path(key).extension().string();
    for (char& c : ext) c = (char)std::tolower((unsigned char)c);
    return ext == ".wav" || ext == ".ogg" || ext == ".mp3" || ext == ".flac";
}

namespace {

struct Prepared {
    std::vector<uint8_t> stored;
    uint64_t rawSize = 0, hash = 0;
    uint32_t codec = content::pack::Raw;
    uint32_t flags = 0;
    std::string error;
    char failed[160] = "";   // what an exception said (no allocation in the handler)
};

bool readWhole(const fs::path& p, std::vector<uint8_t>& out) {
    std::ifstream f(p, std::ios::binary);
    if (!f) return false;
    f.seekg(0, std::ios::end);
    const std::streamoff n = f.tellg();
    if (n < 0) return false;
    f.seekg(0);
    out.resize((size_t)n);
    return !n || (bool)f.read(reinterpret_cast<char*>(out.data()), n);
}

void prepare(const PackInput& in, int level, Prepared& p) {
    std::vector<uint8_t> raw;
    if (!readWhole(in.source, raw)) { p.error = in.source.string() + ": cannot be read"; return; }
    p.rawSize = raw.size();
    p.hash = XXH64(raw.data(), raw.size(), 0);
    if (in.stream) {
        // Raw, then a hash per block: a range is checked by its blocks alone.
        p.flags = content::pack::Stream;
        const uint64_t blocks = content::pack::streamBlocks(raw.size());
        p.stored = std::move(raw);
        p.stored.resize((size_t)(p.rawSize + blocks * 8));
        for (uint64_t b = 0; b < blocks; ++b) {
            const uint64_t at = b * content::pack::kStreamBlock;
            const uint64_t h = XXH64(p.stored.data() + at,
                                     (size_t)std::min<uint64_t>(content::pack::kStreamBlock, p.rawSize - at), 0);
            for (int k = 0; k < 8; ++k) p.stored[(size_t)(p.rawSize + b * 8 + k)] = (uint8_t)(h >> (8 * k));
        }
        return;
    }
    std::vector<uint8_t> z(ZSTD_compressBound(raw.size()));
    const size_t n = ZSTD_compress(z.data(), z.size(), raw.data(), raw.size(), level);
    // Compressed only when it saves at least 1/32: below that the decompress
    // costs more at load than the bytes save on disk.
    if (!ZSTD_isError(n) && n + n / 32 < raw.size()) {
        z.resize(n);
        p.stored = std::move(z);
        p.codec = content::pack::Zstd;
    } else {
        p.stored = std::move(raw);
    }
}

uint64_t alignUp(uint64_t v, uint64_t a) { return (v + a - 1) / a * a; }

}  // namespace

static bool writePackOrThrow(const fs::path& out, std::vector<PackInput> inputs, PackStats* stats, std::string& why,
                      int level, unsigned threads) {
    using namespace content::pack;
    std::sort(inputs.begin(), inputs.end(), [](const PackInput& a, const PackInput& b) { return a.key < b.key; });
    for (size_t i = 0; i < inputs.size(); ++i) {
        const std::string& k = inputs[i].key;
        if (!validKey(k)) {
            why = "'" + k + "' is not a relative '/'-separated path";
            return false;
        }
        if (i && inputs[i - 1].key == k) { why = "'" + k + "' twice"; return false; }
    }
    if (inputs.size() > kMaxEntries) { why = "too many entries"; return false; }

    // Compress in parallel; each entry's bytes depend only on itself.
    std::vector<Prepared> prepared(inputs.size());
    if (!threads) threads = std::max(1u, std::thread::hardware_concurrency() > 2 ? std::thread::hardware_concurrency() - 2 : 1u);
    threads = std::min<unsigned>(threads, (unsigned)std::max<size_t>(1, inputs.size()));
    // Nothing may leave a worker (std::terminate): an exception is that entry's
    // error. A thread the OS will not start is not a failure: fewer threads
    // share the work, down to this one alone, and every one started is joined.
    std::atomic<size_t> next{0};
    auto work = [&]() noexcept {
        for (size_t i; (i = next.fetch_add(1)) < inputs.size();) {
            try {
                prepare(inputs[i], level, prepared[i]);
            } catch (const std::bad_alloc&) {
                std::snprintf(prepared[i].failed, sizeof prepared[i].failed, "no memory");
            } catch (const std::exception& e) {
                std::snprintf(prepared[i].failed, sizeof prepared[i].failed, "%s", e.what());
            } catch (...) {
                std::snprintf(prepared[i].failed, sizeof prepared[i].failed, "an exception that is not a std::exception");
            }
        }
    };
    std::vector<std::thread> pool;
    try {
        pool.reserve(threads);
        for (unsigned t = 0; t < threads; ++t) pool.emplace_back(work);
    } catch (...) {   // std::system_error from the OS, or no memory for the vector
    }
    work();   // this thread helps; alone when none started
    for (auto& t : pool) t.join();
    for (size_t i = 0; i < prepared.size(); ++i)
        if (prepared[i].failed[0]) {
            why = inputs[i].source.string() + ": " + prepared[i].failed;
            return false;
        }
    for (const Prepared& p : prepared)
        if (!p.error.empty()) { why = p.error; return false; }

    // Layout: header, blobs (aligned), strings, entries.
    std::string strings;
    std::vector<Entry> entries(inputs.size());
    uint64_t at = sizeof(Header);
    PackStats st;
    for (size_t i = 0; i < inputs.size(); ++i) {
        const Prepared& p = prepared[i];
        Entry& e = entries[i];
        std::memset(&e, 0, sizeof e);
        e.pathOffset = (uint32_t)strings.size();
        e.pathSize = (uint32_t)inputs[i].key.size();
        strings += inputs[i].key;
        const bool map = p.codec == Raw && p.stored.size() >= kMapThreshold;
        at = alignUp(at, map ? kMapAlign : kBlobAlign);
        e.offset = at;
        e.storedSize = p.stored.size();
        e.rawSize = p.rawSize;
        e.codec = p.codec;
        e.flags = p.flags;
        e.hash = p.hash;
        at += p.stored.size();
        ++st.entries;
        st.compressed += p.codec == Zstd;
        st.rawBytes += p.rawSize;
        st.storedBytes += p.stored.size();
    }
    Header h;
    std::memset(&h, 0, sizeof h);
    h.magic = kMagic;
    h.version = kVersion;
    h.entryCount = (uint32_t)entries.size();
    h.stringsOffset = alignUp(at, kBlobAlign);
    h.stringsSize = strings.size();
    h.entriesOffset = alignUp(h.stringsOffset + h.stringsSize, 8);
    XXH64_state_t* xs = XXH64_createState();
    XXH64_reset(xs, 0);
    XXH64_update(xs, strings.data(), strings.size());
    XXH64_update(xs, entries.data(), entries.size() * sizeof(Entry));
    h.tocHash = XXH64_digest(xs);
    XXH64_freeState(xs);

    std::error_code ec;
    fs::create_directories(out.parent_path(), ec);
    const fs::path tmp = out.string() + ".part";
    {
        std::ofstream f(tmp, std::ios::binary | std::ios::trunc);
        if (!f) { why = tmp.string() + ": cannot be written"; return false; }
        uint64_t pos = 0;
        static const char zeros[kMapAlign] = {};
        auto pad = [&](uint64_t to) {
            while (pos < to) {
                const uint64_t n = std::min<uint64_t>(to - pos, sizeof zeros);
                f.write(zeros, (std::streamsize)n);
                pos += n;
            }
        };
        f.write(reinterpret_cast<const char*>(&h), sizeof h);
        pos = sizeof h;
        for (size_t i = 0; i < entries.size(); ++i) {
            pad(entries[i].offset);
            f.write(reinterpret_cast<const char*>(prepared[i].stored.data()), (std::streamsize)prepared[i].stored.size());
            pos += prepared[i].stored.size();
        }
        pad(h.stringsOffset);
        f.write(strings.data(), (std::streamsize)strings.size());
        pos += strings.size();
        pad(h.entriesOffset);
        f.write(reinterpret_cast<const char*>(entries.data()), (std::streamsize)(entries.size() * sizeof(Entry)));
        if (!f.flush()) { why = tmp.string() + ": write failed (disk full?)"; return false; }
    }
    fs::rename(tmp, out, ec);
    if (ec) { why = out.string() + ": " + ec.message(); return false; }
    if (stats) *stats = st;
    return true;
}

// What the build calls: a packaging failure, never an exception out of it.
bool writePack(const fs::path& out, std::vector<PackInput> inputs, PackStats* stats, std::string& why, int level,
               unsigned threads) {
    try {
        return writePackOrThrow(out, std::move(inputs), stats, why, level, threads);
    } catch (const std::bad_alloc&) {
        why = "no memory to write " + out.filename().string();
    } catch (const std::exception& e) {
        why = out.filename().string() + ": " + e.what();
    }
    return false;
}

std::map<std::string, std::vector<std::string>> planPacks(
    const std::map<std::string, std::set<std::string>>& levelFiles, const std::set<std::string>& all) {
    std::map<std::string, int> users;
    for (const auto& [lvl, keys] : levelFiles)
        for (const std::string& k : keys)
            if (all.count(k)) ++users[k];
    std::map<std::string, std::vector<std::string>> plan;
    std::set<std::string> placed;
    for (const auto& [lvl, keys] : levelFiles) {
        const std::string name = "level-" + fs::path(lvl).stem().string();
        for (const std::string& k : keys)
            if (all.count(k) && users[k] == 1) {
                plan[name].push_back(k);
                placed.insert(k);
            }
    }
    for (const std::string& k : all)
        if (!placed.count(k)) plan["shared"].push_back(k);
    for (auto& [n, keys] : plan) std::sort(keys.begin(), keys.end());
    return plan;
}

}  // namespace pkg
