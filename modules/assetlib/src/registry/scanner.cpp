// ── Filesystem scan ──────────────────────────────────────────────────────────
// Walk the asset root, reconcile it with the registry, detect moves by content
// hash. The hot path of a warm editor start, and the only registry code that
// touches the filesystem — which is why the stat and hash helpers live here
// rather than in a shared header: nothing else needs them.
#include "assetlib/asset_registry.h"
#include "assetlib/log.h"
#include "assetlib/ddc.h"
#include "registry/internal.h"

#include <cstdio>
#include <cstring>
#include <filesystem>
#include <optional>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <chrono>
#include <utility>
#include <vector>

namespace assetlib {

// ── Content hash ──────────────────────────────────────────────────────────────
// BLAKE3-256 (64 hex chars) — the SAME hash the DDC keys cooked output by, so
// the registry's source_hash feeds straight into DDC key computation. The old
// FNV-1a 64-bit hash (16 hex chars) was fine for local change detection but
// is unsafe to content-address a shared cache with; scan() detects the short
// legacy format and rehashes in place.
static std::string hashFile(const std::filesystem::path& p) {
    return blake3File(p);
}

// A new asset's uuid, from where it is in the project, so every machine and
// every clone names it the same (WO-157). A random one made each registry name
// the same file differently, and a cooked scene records `meshs/<uuid>.cooked`:
// two fresh cooks of one project, even on one machine, gave two scenes, and a
// scene from a shared cook cache named files the other machine did not have.
// RFC 9562 version 8 (name-derived, our own hash): BLAKE3 of the project-
// relative path, '/'-separated. `salt` > 0 when the plain one is taken: a file
// moved keeps its uuid, so a new file at its old path derives again, still
// the same on every machine that saw the same history.
static UUID uuidFromPath(const std::string& rel, int salt) {
    const std::string name = "engine-asset:" + rel + (salt ? "#" + std::to_string(salt) : std::string());
    const std::string hex = blake3Bytes(name.data(), name.size());
    UUID u = UUID::fromString(hex.substr(0, 32));
    u.bytes[6] = uint8_t((u.bytes[6] & 0x0F) | 0x80);   // version 8
    u.bytes[8] = uint8_t((u.bytes[8] & 0x3F) | 0x80);   // RFC variant
    return u;
}
static bool isLegacyHash(const std::string& h) { return h.size() != 64; }

// ── The sidecar: an asset's committed identity (WO-144, DR-0049) ─────────────
// `barrel.glb` has `barrel.glb.asset` beside it, committed with it:
//     # The asset's identity (engine, WO-144): commit it with the asset and move them together.
//     uuid = "3f2c...-...."
// It, not the database under .cache/, says which asset a file is: the
// database is a cache rebuilt from the sidecars. A scan writes one for an
// asset that has none; it never deletes one.
static std::filesystem::path sidecarOf(const std::filesystem::path& file) {
    std::filesystem::path s = file;
    s += kSidecarSuffix;
    return s;
}
enum class SidecarRead { None, Ok, Malformed };
static SidecarRead readSidecar(const std::filesystem::path& file, UUID& out) {
    std::FILE* f = std::fopen(sidecarOf(file).string().c_str(), "rb");
    if (!f) return SidecarRead::None;
    char buf[512];
    const size_t n = std::fread(buf, 1, sizeof buf - 1, f);
    std::fclose(f);
    buf[n] = 0;
    for (const char* line = buf; *line;) {
        const char* end = std::strchr(line, '\n');
        std::string l(line, end ? size_t(end - line) : std::strlen(line));
        line = end ? end + 1 : line + l.size();
        size_t a = l.find_first_not_of(" \t");
        if (a == std::string::npos || l[a] == '#') continue;
        if (l.compare(a, 4, "uuid") != 0) continue;
        const size_t q1 = l.find('"', a), q2 = q1 == std::string::npos ? q1 : l.find('"', q1 + 1);
        if (q2 == std::string::npos) return SidecarRead::Malformed;
        const std::string text = l.substr(q1 + 1, q2 - q1 - 1);
        out = UUID::fromString(text);
        return !out.isNull() && out.toString() == text ? SidecarRead::Ok : SidecarRead::Malformed;
    }
    return SidecarRead::Malformed;
}
static bool writeSidecar(const std::filesystem::path& file, const UUID& u) {
    const std::filesystem::path side = sidecarOf(file);
    const std::filesystem::path tmp = side.string() + ".tmp";
    std::FILE* f = std::fopen(tmp.string().c_str(), "wb");
    if (!f) return false;
    const std::string text = "# The asset's identity (engine, WO-144): commit it with the asset and move them together.\n"
                             "uuid = \"" + u.toString() + "\"\n";
    const bool ok = std::fwrite(text.data(), 1, text.size(), f) == text.size();
    if (std::fclose(f) != 0 || !ok) { std::error_code ec; std::filesystem::remove(tmp, ec); return false; }
    std::error_code ec;
    std::filesystem::rename(tmp, side, ec);
    if (ec) std::filesystem::remove(tmp, ec);
    return !ec;
}

// ── Stat helpers ─────────────────────────────────────────────────────────────
// std::filesystem, NOT ::stat(p.string().c_str()). `path::string()` renders the
// NATIVE NARROW encoding, which on Windows is the active ANSI code page — so a
// source file whose name contains any non-ASCII character does not round-trip,
// ::stat fails, and statChanged reports "changed" forever. That fails safe (the
// asset recooks) but it recooks on EVERY scan, permanently, for any project with
// an accented or CJK filename. std::filesystem carries the wide path through on
// Windows and needs no encoding conversion at all.
//
// One representation note: file_time_type's epoch is unspecified before C++20's
// clock_cast, so the stored int64 is its raw tick count. That is fine here
// because the value is only ever compared against another value produced by
// this same function — it is a change detector, not a timestamp anyone reads.
// Consequence of the representation change: every record written by an older
// build has an incomparable mtime, so the first scan after this lands reports
// every asset as stat-changed and rehashes it once. That is safe — the hash
// then matches, so it takes the touch-only branch and nothing recooks — but it
// is one slow scan, once.
namespace {
// {mtime ticks, size}, or nullopt if the file cannot be examined at all.
//
// Read from the directory_entry the walk already produced. directory_entry
// CACHES the attributes it obtained while enumerating, so these are memory
// reads; the same two queries against a bare path are two fresh stat() calls,
// paid for every file on every scan even when nothing changed. On a 643-asset
// project that is ~1300 syscalls per warm start doing no useful work.
std::optional<std::pair<int64_t,int64_t>>
fileStamp(const std::filesystem::directory_entry& e) {
    std::error_code ec;
    const auto t = e.last_write_time(ec);
    if (ec) return std::nullopt;
    const auto sz = e.file_size(ec);
    if (ec) return std::nullopt;
    return std::make_pair((int64_t)t.time_since_epoch().count(), (int64_t)sz);
}
// Is this record's project-relative sourcePath under the root being scanned?
// Accepts either separator at the boundary. Stored paths are now normalised to
// forward slashes (AssetRegistry::sourcePathKey), so this tolerance is for
// registries written by an older build — not the primary mechanism it used to be.
bool underScannedRoot(const std::string& sourcePath, const std::string& prefix) {
    if (prefix.empty()) return true;
    if (sourcePath.size() <= prefix.size()) return false;
    if (sourcePath.compare(0, prefix.size(), prefix) != 0) return false;
    const char sep = sourcePath[prefix.size()];
    return sep == '/' || sep == '\\';
}

} // namespace

bool AssetRegistry::statChanged(const AssetRecord& rec,
                                const std::filesystem::directory_entry& e) {
    const auto s = fileStamp(e);
    if (!s) return true;                    // unreadable — assume changed
    return rec.sourceMtime != s->first || rec.sourceSize != s->second;
}

static void fillStat(AssetRecord& rec,
                     const std::filesystem::directory_entry& e) {
    if (const auto s = fileStamp(e)) {
        rec.sourceMtime = s->first;
        rec.sourceSize  = s->second;
    }
}


// ── Scanner ───────────────────────────────────────────────────────────────────
int AssetRegistry::scan(const std::filesystem::path& assetsRoot,
                        const std::filesystem::path& projectRoot) {
    // Timed because this is the warm-start hot path and the cost is invisible
    // otherwise: a scan that walks 600 files and cooks nothing still stats every
    // one of them, and nobody notices it doubling.
    const auto t0 = std::chrono::steady_clock::now();
    int scanned=0;
    int changed=0;
    std::unordered_set<std::string> seen;

    // Wrap all writes in one transaction — N individual writes become 1.
    // On a 10,000-asset project this is the difference between 10s and 100ms.
    // RAII: the scan walks the filesystem and can throw (or return early), and
    // an abandoned BEGIN leaves this connection stuck in an open transaction
    // for its whole lifetime — every later write fails and the DB looks
    // locked. The guard rolls back unless we reach the explicit commit.
    struct Transaction {
        sqlite3* db;
        bool     done = false;
        explicit Transaction(sqlite3* d) : db(d) {
            sqlite3_exec(db, "BEGIN;", nullptr, nullptr, nullptr);
        }
        void commit() {
            if (done) return;
            sqlite3_exec(db, "COMMIT;", nullptr, nullptr, nullptr);
            done = true;
        }
        ~Transaction() {
            if (!done) sqlite3_exec(db, "ROLLBACK;", nullptr, nullptr, nullptr);
        }
    } txn(db(m_db));

    // Move detection needs to look up records by content hash. Querying all()
    // per new file was O(new × total) full-table scans — a 10k-asset first
    // scan meant 10k SELECT *, i.e. 100M rows walked. Snapshot ONCE into a
    // hash index instead, built lazily so an up-to-date tree never pays for
    // it. `claimed` keeps one record from being re-pointed by two different
    // files: the old per-file all() re-read picked that up via the `seen`
    // check, a snapshot cannot.
    // The same snapshot also serves the existence check for EVERY walked file.
    // That used to be findBySourcePath(rel) per file, which is not merely N
    // queries — it builds the SQL with string concatenation and calls
    // sqlite3_prepare_v2 every time, so it is N statement COMPILATIONS, and
    // compilation is the expensive half. One all() replaces all of them.
    //
    // Safe as a snapshot because each `rel` is visited at most once by the
    // directory walk, so nothing looks up a record this scan already wrote.
    // Duplicate source_path rows (the index is not UNIQUE) keep the first, which
    // is what the old SELECT ... LIMIT-one behaviour did too.
    std::unordered_map<std::string, std::vector<AssetRecord>> byHash;
    std::unordered_map<std::string, AssetRecord>              bySourcePath;
    std::unordered_set<std::string> claimed;
    bool haveIndex = false;
    auto buildIndex = [&] {
        if (haveIndex) return;
        for (auto& rec : all()) {
            byHash[rec.sourceHash].push_back(rec);
            bySourcePath.emplace(rec.sourcePath, rec);
        }
        haveIndex = true;
    };
    auto hashIndex = [&]() -> decltype(byHash)& { buildIndex(); return byHash; };

    // error_code overload: an unreadable directory mid-walk must not throw
    // past the transaction guard (it would still roll back, but a scan that
    // reports what it managed to do beats one that unwinds into the caller).
    // Normalised ONCE, because the relative path below is computed lexically
    // against it and a non-normal root would produce a different string than
    // fs::relative did — which the registry would read as every asset moving.
    const std::filesystem::path rootNorm = projectRoot.lexically_normal();

    // Project-relative prefix of the root being scanned, in exactly the form
    // sourcePath is stored in (same lexically_relative + .string()), so the
    // comparison below cannot disagree with what the walk wrote. Empty or "."
    // means the scanned root IS the project root, so every record is in scope.
    // generic_string(), not string(): sourcePath is stored with forward slashes
    // on every platform (see AssetRegistry::sourcePathKey), so the prefix this is
    // compared against must be in the same dialect or every Windows record reads
    // as out of scope.
    std::string scanPrefix =
        assetsRoot.lexically_normal().lexically_relative(rootNorm).generic_string();
    if (scanPrefix == ".") scanPrefix.clear();

    // Walked with increment(ec), not a range-for: the range-for's ++ is the
    // throwing overload, so a symlink loop, an unreadable entry or a path past
    // PATH_MAX threw out of scan() and took the tool, player or editor with it
    // (BUG-0118). The ec constructor above was never enough on its own.
    std::vector<std::string> unreadableDirs;   // project-relative, with a trailing '/'
    std::vector<std::filesystem::path> sidecars;   // every *.asset seen, for the orphan report
    // An asset outside the project (an engine root scanned against it, "../")
    // gets no sidecar written from here: its identity is its own tree's.
    auto ownSidecar = [](const std::string& rel) { return rel.rfind("../", 0) != 0; };
    auto saySidecar = [&](const std::filesystem::path& file, const std::string& rel, const UUID& u) {
        if (!ownSidecar(rel)) return;
        if (!writeSidecar(file, u))
            log(LogLevel::Warning, "AssetLib", "scan: cannot write %s%s; its identity stays in this machine's cache only",
                rel.c_str(), kSidecarSuffix);
    };
    // A new uuid for `rel`: path-derived, salted past any taken one.
    auto freshUuid = [&](const std::string& rel) {
        UUID u;
        for (int salt = 0;; ++salt) {
            u = uuidFromPath(rel, salt);
            if (!claimed.count(u.toString()) && !findByUUID(u)) return u;
        }
    };
    // A record that must take the sidecar's uuid: the row is keyed by uuid,
    // so it is written again under the new one. Its cooked output was named
    // for the old uuid, so it cooks again.
    auto rekey = [&](AssetRecord rec, const UUID& to) {
        remove(rec.uuid);
        rec.uuid = to;
        rec.cookedPath.clear();
        rec.ddcKey.clear();
        if (rec.state != AssetState::Missing) rec.state = AssetState::Registered;
        insert(rec);
        return rec;
    };
    std::error_code walkEc;
    std::filesystem::recursive_directory_iterator walk(
        assetsRoot, std::filesystem::directory_options::skip_permission_denied, walkEc);
    for (; !walkEc && walk != std::filesystem::recursive_directory_iterator(); walk.increment(walkEc)) {
        const std::filesystem::directory_entry& entry = *walk;
        std::error_code entryEc;
        // A folder the scan cannot open is said by name, and the assets under
        // it keep their records: skip_permission_denied used to pass over it in
        // silence, and the sweep below then marked everything in it Missing, as
        // if deleted (WO-117).
        if (entry.is_directory(entryEc)) {
            std::error_code dirEc;
            std::filesystem::directory_iterator probe(entry.path(), dirEc);
            if (dirEc) {
                const std::string rel = entry.path().lexically_relative(rootNorm).generic_string();
                log(LogLevel::Warning, "AssetLib", "scan: cannot read folder %s: %s; the assets in it keep their records",
                            rel.c_str(), dirEc.message().c_str());
                unreadableDirs.push_back(rel + "/");
                walk.disable_recursion_pending();
            }
            continue;
        }
        if (!entry.is_regular_file(entryEc)) {   // a loop or a dangling link: skipped
            if (entryEc)
                log(LogLevel::Warning, "AssetLib", "scan: skipped %s: %s",
                            entry.path().string().c_str(), entryEc.message().c_str());
            continue;
        }
        auto ext=entry.path().extension().string();
        for (auto& c:ext) c=static_cast<char>(std::tolower(c));
        if (ext == kSidecarSuffix) {   // checked for an asset after the walk
            sidecars.push_back(entry.path());
            continue;
        }
        if (assetTypeFromExtension(ext)==AssetType::Unknown) continue;

        ++scanned;
        // lexically_relative, NOT fs::relative. fs::relative runs
        // weakly_canonical on both operands first, which stats every component
        // of every path — filesystem work, per file, to answer a question that is
        // pure string manipulation once the root is normalised. The walked paths
        // are all built by the iterator from that same root, so they are already
        // in normal form and the lexical answer is identical.
        // generic_string(): the stored key is separator-portable. With .string()
        // this was `assets\before.png` on Windows while every caller looks up
        // `assets/before.png`, so findBySourcePath missed and the registry looked
        // empty — cook_hardening_test's "the file registered" and "both roots
        // registered their asset" were reporting exactly that.
        auto rel=entry.path().lexically_relative(rootNorm).generic_string();
        seen.insert(rel);
        buildIndex();
        std::optional<AssetRecord> existing;
        if (auto it = bySourcePath.find(rel); it != bySourcePath.end())
            existing = it->second;

        UUID side;
        const SidecarRead sr = readSidecar(entry.path(), side);
        if (sr == SidecarRead::Malformed)
            log(LogLevel::Warning, "AssetLib", "scan: %s%s is not an asset sidecar (no uuid = \"...\"); left as it is",
                rel.c_str(), kSidecarSuffix);
        const bool hasSide = sr == SidecarRead::Ok;

        if (existing) {
            if (!hasSide) {
                // An asset this cache knew before sidecars (or whose sidecar
                // was deleted): its identity is written down now, as is.
                if (sr == SidecarRead::None) saySidecar(entry.path(), rel, existing->uuid);
            } else if (side != existing->uuid) {
                // The committed identity wins over this machine's cache (a
                // teammate's asset pulled over a path this cache named itself),
                // unless another file here already holds it: then this one is
                // a copy, and keeps the cache's, written into its sidecar.
                const std::optional<AssetRecord> holder = findByUUID(side);
                const bool heldElsewhere = claimed.count(side.toString()) ||
                    (holder && holder->sourcePath != rel && std::filesystem::exists(projectRoot / holder->sourcePath));
                if (heldElsewhere) {
                    log(LogLevel::Warning, "AssetLib", "Copied: %s carried %s's identity (%s); it keeps its own, %s",
                        rel.c_str(), holder ? holder->sourcePath.c_str() : "another asset", side.toString().c_str(),
                        existing->uuid.toString().c_str());
                    saySidecar(entry.path(), rel, existing->uuid);
                } else {
                    if (holder) remove(holder->uuid);   // a stale row for a file that is gone
                    log(LogLevel::Info, "AssetLib", "Identity: %s is %s, as its sidecar says (this cache had %s)",
                        rel.c_str(), side.toString().c_str(), existing->uuid.toString().c_str());
                    existing = rekey(*existing, side);
                    ++changed;
                }
            }
            claimed.insert(existing->uuid.toString());
            // The file is here, so a Missing state is wrong — either it came
            // back, or an older build's unscoped sweep mis-marked it (see the
            // sweep below). Clear it and let cookAll promote to Ready once it
            // confirms the output is current; state is not what decides
            // staleness, so this cannot trigger a spurious recook.
            if (existing->state == AssetState::Missing) {
                existing->state = AssetState::Registered;
                fillStat(*existing, entry);
                update(*existing);
                ++changed;
                continue;
            }
            // Fast skip only when the stat is unchanged AND the stored hash is
            // already BLAKE3 — legacy FNV hashes are upgraded in place once.
            if (!statChanged(*existing, entry)
                    && !isLegacyHash(existing->sourceHash)) continue;
            auto newHash=hashFile(entry.path());
            if (newHash.empty())
                log(LogLevel::Warning, "AssetLib", "scan: cannot read %s; its cook will fail, saying why", rel.c_str());
            if (newHash==existing->sourceHash) {
                fillStat(*existing,entry); update(*existing);        // touch only
            } else {
                existing->sourceHash=newHash;
                existing->state=AssetState::Stale;
                fillStat(*existing,entry);
                update(*existing);
                log(LogLevel::Info, "AssetLib", "Stale: %s",rel.c_str());
                ++changed;
            }
        } else {
            auto newHash=hashFile(entry.path());
            if (newHash.empty())
                log(LogLevel::Warning, "AssetLib", "scan: cannot read %s; its cook will fail, saying why", rel.c_str());

            if (hasSide) {
                const std::optional<AssetRecord> holder = findByUUID(side);
                const bool taken = claimed.count(side.toString()) != 0;
                const bool originalHere = holder && holder->sourcePath != rel &&
                    (seen.count(holder->sourcePath) || std::filesystem::exists(projectRoot / holder->sourcePath));
                if (taken || originalHere) {
                    // Two files, one identity: the one at the asset's recorded
                    // path keeps it; this copy gets its own, and is told so.
                    AssetRecord rec;
                    rec.uuid = freshUuid(rel);
                    rec.type = assetTypeFromExtension(ext);
                    rec.state = AssetState::Registered; rec.sourcePath = rel;
                    rec.sourceHash = newHash;
                    fillStat(rec, entry);
                    insert(rec);
                    claimed.insert(rec.uuid.toString());
                    log(LogLevel::Warning, "AssetLib", "Copied: %s carried %s's identity (%s); it is given its own, %s",
                        rel.c_str(), holder ? holder->sourcePath.c_str() : "another asset", side.toString().c_str(),
                        rec.uuid.toString().c_str());
                    saySidecar(entry.path(), rel, rec.uuid);
                    ++changed;
                    continue;
                }
                if (holder) {
                    // Moved with its sidecar: the record follows the file,
                    // whatever its content did meanwhile.
                    AssetRecord moved = *holder;
                    claimed.insert(side.toString());
                    log(LogLevel::Info, "AssetLib", "Moved: %s -> %s (%s, by its sidecar)",
                        moved.sourcePath.c_str(), rel.c_str(), side.toString().c_str());
                    moved.sourcePath = rel;
                    if (moved.sourceHash != newHash) { moved.sourceHash = newHash; moved.state = AssetState::Stale; }
                    else if (moved.state == AssetState::Missing)
                        moved.state = moved.cookedPath.empty() ? AssetState::Registered : AssetState::Ready;
                    fillStat(moved, entry);
                    update(moved);
                    ++changed;
                    continue;
                }
                // A clone with no cache, or an asset added elsewhere: the
                // sidecar's identity, as it was committed.
                AssetRecord rec;
                rec.uuid = side;
                rec.type = assetTypeFromExtension(ext);
                rec.state = AssetState::Registered; rec.sourcePath = rel;
                rec.sourceHash = newHash;
                fillStat(rec, entry);
                insert(rec);
                claimed.insert(side.toString());
                log(LogLevel::Info, "AssetLib", "New: %s -> %s (from its sidecar)", rel.c_str(), side.toString().c_str());
                ++changed;
                continue;
            }

            // Moved/renamed file? Same content hash as a record whose source
            // file is gone — re-point that record instead of minting a new
            // UUID, so scene references (which key on UUID) survive renames.
            std::optional<AssetRecord> moved;
            auto& index = hashIndex();
            // Never by an empty hash: every unreadable file has it.
            if (auto it = newHash.empty() ? index.end() : index.find(newHash); it != index.end()) {
                for (auto& rec : it->second) {
                    if (rec.sourcePath==rel) continue;
                    if (claimed.count(rec.uuid.toString())) continue;  // taken
                    if (seen.count(rec.sourcePath)) continue;          // still present
                    if (std::filesystem::exists(projectRoot/rec.sourcePath)) continue;
                    moved=rec; break;
                }
            }
            if (moved) {
                claimed.insert(moved->uuid.toString());
                log(LogLevel::Info, "AssetLib", "Moved: %s -> %s (%s)",
                            moved->sourcePath.c_str(),rel.c_str(),
                            moved->uuid.toString().c_str());
                moved->sourcePath=rel;
                // Content is identical, so an existing cooked binary is still
                // valid; only revive records previously marked Missing.
                if (moved->state==AssetState::Missing)
                    moved->state=moved->cookedPath.empty()
                        ? AssetState::Registered : AssetState::Ready;
                fillStat(*moved,entry);
                update(*moved);
                if (sr == SidecarRead::None) saySidecar(entry.path(), rel, moved->uuid);
                ++changed;
                continue;
            }

            AssetRecord rec;
            rec.uuid = freshUuid(rel);
            claimed.insert(rec.uuid.toString());
            rec.type=assetTypeFromExtension(ext);
            rec.state=AssetState::Registered; rec.sourcePath=rel;
            rec.sourceHash=newHash;
            fillStat(rec,entry);
            insert(rec);
            log(LogLevel::Info, "AssetLib", "New: %s -> %s",rel.c_str(),rec.uuid.toString().c_str());
            if (sr == SidecarRead::None) saySidecar(entry.path(), rel, rec.uuid);
            ++changed;
        }
    }
    // Mark deleted files as Missing. Deliberately a FRESH all(), not the
    // snapshot above: move detection re-points a record's sourcePath during the
    // walk, and the snapshot still holds that record under its OLD path. Reading
    // the snapshot here would find the old path absent from `seen` and mark the
    // asset Missing — immediately after correctly re-pointing it. The extra query
    // buys freshness, which this loop cannot do without.
    //
    // SCOPED TO THE ROOT JUST SCANNED. One registry holds records from more than
    // one root: CookService scans the project's assets AND the engine's own
    // defaults against the same projectRoot, and the runtime scans only the
    // project's. An unscoped sweep therefore had every scan declaring the OTHER
    // root's assets deleted — the project scan marked every engine shader
    // Missing, the engine scan marked every project asset Missing, and a plain
    // editor boot marked all the engine defaults Missing every time. A scan of
    // root X can only make claims about assets under X.
    // A walk that stopped early has not seen everything, so it cannot say
    // what is gone: no sweep then, or every asset after the error would be
    // marked Missing.
    for (auto& rec : walkEc ? std::vector<AssetRecord>{} : all()) {
        if (rec.state==AssetState::Missing) continue;
        if (!underScannedRoot(rec.sourcePath, scanPrefix)) continue;
        if (seen.count(rec.sourcePath)) continue;
        bool unseeable = false;
        for (const std::string& d : unreadableDirs)
            unseeable = unseeable || rec.sourcePath.compare(0, d.size(), d) == 0;
        if (unseeable) continue;                 // not seen, because not seeable
        setState(rec.uuid,AssetState::Missing);
        log(LogLevel::Info, "AssetLib", "Missing: %s",rec.sourcePath.c_str());
        ++changed;
    }
    // A sidecar with no asset beside it: said, never deleted. Its asset was
    // removed or renamed without it, and the identity may still be wanted.
    for (const std::filesystem::path& sc : sidecars) {
        std::filesystem::path asset = sc;
        asset.replace_extension();   // drops ".asset"
        std::error_code ec;
        if (!std::filesystem::exists(asset, ec))
            log(LogLevel::Warning, "AssetLib", "scan: %s has no asset beside it (moved or deleted without it?); left as it is",
                sc.lexically_relative(rootNorm).generic_string().c_str());
    }
    txn.commit();
    if (walkEc)
        log(LogLevel::Warning, "AssetLib", "scan: %s (partial scan committed; nothing marked Missing)",
                    walkEc.message().c_str());
    const double ms = std::chrono::duration<double, std::milli>(
                          std::chrono::steady_clock::now() - t0).count();
    log(LogLevel::Info, "AssetLib", "scan: %d asset(s) in %.1f ms (%d changed)",
                scanned, ms, changed);
    return changed;
}

} // namespace assetlib
