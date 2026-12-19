#pragma once
// ── Prefabs: a tree of entities placed many times (WO-126) ──────────────────
// A prefab is a file, project-relative (assets/prefabs/Door.prefab):
//
//   {"prefab": 1, "entities": [ the root, then its descendants, parents
//                               before children, each as a scene saves it ]}
//
// Its entities' ids are the prefab's own. A scene saves an instance of it as
// one entry, its root:
//
//   {"id": 123, "parentId": ..., "prefab": {"path": "assets/prefabs/Door.prefab"},
//    "prefabOverrides": {"entities": {"<prefab id>": {"set": {...}, "remove": [...]}},
//                        "removed": [<prefab id>, ...]}}
//
// What a copy keeps of its own (the contract): per entity of the prefab, the
// components it sets ("set": a component's changed fields, or the whole
// component if the prefab's entity has none; a field set to null is one the
// copy does not have), the components it removed ("remove"), and the
// prefab's entities it deleted ("removed", with what is under them). The
// root's Transform and Name are always its own. A kit's component is keyed
// "reflected/<type>". Everything else comes from the file, so an edit to it
// reaches every copy.
//
// expand() turns each entry into the instance's entities, as the file has
// them with the copy's overrides on top, each marked "prefabPart" (which
// instance, which of the file's entities). Their ids are the instance's id
// for the root and a hash of the instance's and the file's ids for the rest:
// the same on every load, so a reference to a part of an instance holds.
// collapse() is the reverse, at save. A reference between the prefab's
// entities is any integer above 2^32 equal to one of their ids (ids are 64
// random bits), moved between the file's ids and the instance's.
//
// Loading (editor), cooking (the game loads only cooked scenes, which hold
// the instances expanded) and the editor's prefab commands all go through
// here. A prefab inside a prefab is not supported: making a prefab writes
// plain entities. prefab_test pins the round trips.
#include "core/json_read.h"
#include <assetlib/sidecar.h>   // an instance's file by its uuid (WO-144)
#include "core/logger.h"

#include <nlohmann/json.hpp>

#include <cmath>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <functional>
#include <map>
#include <optional>
#include <random>
#include <set>
#include <string>
#include <unordered_map>
#include <vector>

namespace prefab {

inline constexpr const char* kFile = "prefab";               // an instance's root: which file
inline constexpr const char* kPart = "prefabPart";           // each entity of an instance
inline constexpr const char* kOverrides = "prefabOverrides"; // a saved instance: what its copy keeps
inline constexpr const char* kExtension = ".prefab";

// The prefab file at a project-relative path, or null when there is none (or
// it is not a prefab). The pointer lives as long as the loader.
using Loader = std::function<const nlohmann::json*(const std::string& path)>;

// ── Ids ─────────────────────────────────────────────────────────────────────
inline uint64_t mix(uint64_t x) {   // splitmix64's finaliser
    x += 0x9E3779B97F4A7C15ull;
    x = (x ^ (x >> 30)) * 0xBF58476D1CE4E5B9ull;
    x = (x ^ (x >> 27)) * 0x94D049BB133111EBull;
    return x ^ (x >> 31);
}
// The id of the copy of prefab entity `source` in the instance whose root's
// id is `instance`. Never 0.
inline uint64_t partId(uint64_t instance, uint64_t source) {
    const uint64_t v = mix(instance ^ mix(source));
    return v ? v : 1;
}
inline uint64_t freshId() {
    static std::mt19937_64 rng{std::random_device{}()};
    uint64_t v = 0;
    while (v == 0) v = rng();
    return v;
}

inline uint64_t idOf(const nlohmann::json& je, const char* key) {
    if (!je.is_object()) return 0;
    const auto it = je.find(key);
    if (it == je.end()) return 0;
    if (it->is_number_unsigned()) return it->get<uint64_t>();
    if (it->is_number_integer()) { const int64_t s = it->get<int64_t>(); return s > 0 ? (uint64_t)s : 0; }
    return 0;
}

// The prefab file's entities, if it is one: an array whose first entity is
// the root (no parent), every id non-zero and different, and every parent
// one of them. Null otherwise, with why.
inline const nlohmann::json* entitiesOf(const nlohmann::json& file, std::string* why = nullptr) {
    auto fail = [why](const char* w) -> const nlohmann::json* { if (why) *why = w; return nullptr; };
    if (!file.is_object() || !file.contains(kFile)) return fail("not a prefab file (no \"prefab\" key)");
    const auto it = file.find("entities");
    if (it == file.end() || !it->is_array() || it->empty()) return fail("no entities");
    // Each entity's parent listed before it: one rule that also refuses an
    // entity under itself, a cycle, and one the root does not reach, and that
    // lets expandOne take a deleted entity's children in one pass (BUG-0271).
    std::set<uint64_t> before;
    for (size_t i = 0; i < it->size(); ++i) {
        const nlohmann::json& pe = (*it)[i];
        const uint64_t id = idOf(pe, "id"), parent = idOf(pe, "parentId");
        if (!pe.is_object() || !id || before.count(id)) return fail("an entity with no id, or a repeated one");
        if (i == 0 && parent) return fail("the first entity (the root) has a parent");
        if (i > 0 && !before.count(parent)) return fail("an entity not under one listed before it");
        before.insert(id);
    }
    return &*it;
}

// ── Components, flat ────────────────────────────────────────────────────────
// An entity's components by key, a kit's as "reflected/<type>"; ids and the
// prefab markers are not components.
using Flat = std::map<std::string, nlohmann::json>;

inline bool notComponent(const std::string& k) {
    return k == "id" || k == "parentId" || k == kFile || k == kPart || k == kOverrides;
}
inline Flat flatten(const nlohmann::json& je) {
    Flat f;
    if (!je.is_object()) return f;
    for (auto it = je.begin(); it != je.end(); ++it) {
        if (notComponent(it.key())) continue;
        if (it.key() == "reflected" && it->is_object()) {
            for (auto r = it->begin(); r != it->end(); ++r) f["reflected/" + r.key()] = *r;
        } else {
            f[it.key()] = *it;
        }
    }
    return f;
}
inline nlohmann::json unflatten(const Flat& f) {
    nlohmann::json je = nlohmann::json::object();
    for (const auto& [k, v] : f) {
        if (k.rfind("reflected/", 0) == 0) je["reflected"][k.substr(10)] = v;
        else je[k] = v;
    }
    return je;
}

// Every integer in `v` that `m` names, replaced by what it maps to.
inline void remapIds(nlohmann::json& v, const std::unordered_map<uint64_t, uint64_t>& m) {
    if (m.empty()) return;
    if (v.is_number_integer()) {
        uint64_t u = 0;
        if (v.is_number_unsigned()) u = v.get<uint64_t>();
        else if (const int64_t s = v.get<int64_t>(); s > 0) u = (uint64_t)s;
        else return;
        if (u <= 0xFFFFFFFFull) return;   // an ordinary number (ids are 64 random bits)
        if (const auto it = m.find(u); it != m.end()) v = it->second;
    } else if (v.is_array() || v.is_object()) {
        for (nlohmann::json& c : v) remapIds(c, m);
    }
}

// Equal as a scene means it: numbers with a fraction compared as the floats
// they are loaded into, so a value read and written back equals itself.
inline bool same(const nlohmann::json& a, const nlohmann::json& b) {
    if (a.is_number_float() || b.is_number_float()) {
        if (!a.is_number() || !b.is_number()) return false;
        return (float)a.get<double>() == (float)b.get<double>();
    }
    if (a.type() != b.type()) {
        if (a.is_number_integer() && b.is_number_integer()) return a == b;   // signed vs unsigned
        return false;
    }
    if (a.is_array()) {
        if (a.size() != b.size()) return false;
        for (size_t i = 0; i < a.size(); ++i)
            if (!same(a[i], b[i])) return false;
        return true;
    }
    if (a.is_object()) {
        if (a.size() != b.size()) return false;
        for (auto it = a.begin(); it != a.end(); ++it) {
            const auto o = b.find(it.key());
            if (o == b.end() || !same(*it, *o)) return false;
        }
        return true;
    }
    return a == b;
}

// What `mine` changes of `base`: an object's changed fields (null for one it
// lacks), anything else whole. Nothing when they are the same.
inline std::optional<nlohmann::json> diff(const nlohmann::json& base, const nlohmann::json& mine) {
    if (base.is_object() && mine.is_object()) {
        nlohmann::json d = nlohmann::json::object();
        for (auto it = mine.begin(); it != mine.end(); ++it) {
            const auto b = base.find(it.key());
            if (b == base.end() || !same(*b, *it)) d[it.key()] = *it;
        }
        for (auto it = base.begin(); it != base.end(); ++it)
            if (!mine.contains(it.key())) d[it.key()] = nullptr;
        if (d.empty()) return std::nullopt;
        return d;
    }
    if (same(base, mine)) return std::nullopt;
    return mine;
}
// diff's reverse: `d` onto `base`.
inline void patch(nlohmann::json& base, const nlohmann::json& d) {
    if (base.is_object() && d.is_object()) {
        for (auto it = d.begin(); it != d.end(); ++it) {
            if (it->is_null()) base.erase(it.key());
            else base[it.key()] = *it;
        }
    } else {
        base = d;
    }
}

// ── Expand: a saved instance into its entities ──────────────────────────────
// One entry (an entity with "prefab" and no "prefabPart") as the instance's
// entities, appended to `out`. False, leaving `out` alone, when its file is
// missing or not a prefab: the entry is then loaded as it is, overrides kept
// as a component this engine cannot read, and saved back unchanged.
inline bool expandOne(const nlohmann::json& entry, const Loader& load, nlohmann::json& out) {
    const nlohmann::json& ref = entry[kFile];
    const std::string path = ref.is_object() ? jsonread::readString(ref, "path") : std::string{};
    const uint64_t instance = idOf(entry, "id");
    const nlohmann::json* file = path.empty() || !load ? nullptr : load(path);
    std::string why = path.empty() ? "no path" : "not found";
    const nlohmann::json* list = file ? entitiesOf(*file, &why) : nullptr;
    if (!list || !instance) {
        LOG_WARN("Prefab", "instance %llu of '%s' is not expanded: %s — kept as saved",
                 (unsigned long long)instance, path.c_str(), instance ? why.c_str() : "it has no id");
        return false;
    }
    const nlohmann::json none = nlohmann::json::object();
    const auto ovIt = entry.find(kOverrides);
    const nlohmann::json& ov = ovIt != entry.end() && ovIt->is_object() ? *ovIt : none;
    const auto entsIt = ov.find("entities");
    const nlohmann::json& ents = entsIt != ov.end() && entsIt->is_object() ? *entsIt : none;
    std::set<uint64_t> removed;
    if (const auto r = ov.find("removed"); r != ov.end() && r->is_array())
        for (const nlohmann::json& v : *r)
            if (v.is_number_integer()) removed.insert(v.get<uint64_t>());

    const uint64_t rootSource = idOf((*list)[0], "id");
    std::unordered_map<uint64_t, uint64_t> toInstance;   // the file's ids to this instance's
    for (const nlohmann::json& pe : *list) {
        const uint64_t p = idOf(pe, "id");
        toInstance[p] = p == rootSource ? instance : partId(instance, p);
    }
    for (const nlohmann::json& pe : *list) {
        const uint64_t p = idOf(pe, "id"), parent = idOf(pe, "parentId");
        if (p != rootSource && (removed.count(p) || removed.count(parent))) {
            removed.insert(p);   // what is under a deleted entity goes with it
            continue;
        }
        Flat f = flatten(pe);
        if (const auto e = ents.find(std::to_string(p)); e != ents.end() && e->is_object()) {
            if (const auto set = e->find("set"); set != e->end() && set->is_object())
                for (auto it = set->begin(); it != set->end(); ++it) {
                    auto have = f.find(it.key());
                    if (have == f.end()) f[it.key()] = *it;
                    else patch(have->second, *it);
                }
            if (const auto rm = e->find("remove"); rm != e->end() && rm->is_array())
                for (const nlohmann::json& k : *rm)
                    if (k.is_string()) f.erase(k.get<std::string>());
        }
        nlohmann::json je = unflatten(f);
        remapIds(je, toInstance);
        je["id"] = toInstance[p];
        if (p == rootSource) {
            if (const uint64_t pp = idOf(entry, "parentId")) je["parentId"] = pp;
            je[kFile] = {{"path", path}};
        } else {
            je["parentId"] = toInstance[parent];
        }
        je[kPart] = {{"root", instance}, {"source", p}};
        out.push_back(std::move(je));
    }
    return true;
}

// Every saved instance in the scene, expanded in place. Entities already
// expanded (with "prefabPart": undo, Play's snapshot) are left alone.
inline void expand(nlohmann::json& scene, const Loader& load) {
    if (!scene.is_object()) return;
    const auto it = scene.find("entities");
    if (it == scene.end() || !it->is_array()) return;
    bool any = false;
    for (const nlohmann::json& je : *it)
        if (je.is_object() && je.contains(kFile) && !je.contains(kPart)) { any = true; break; }
    if (!any) return;
    nlohmann::json out = nlohmann::json::array();
    for (const nlohmann::json& je : *it) {
        if (je.is_object() && je.contains(kFile) && !je.contains(kPart)) {
            nlohmann::json mine = nlohmann::json::array();
            if (expandOne(je, load, mine)) {
                for (nlohmann::json& e : mine) out.push_back(std::move(e));
                continue;
            }
        }
        out.push_back(je);
    }
    *it = std::move(out);
}

// ── Collapse: an instance's entities into one saved entry ───────────────────
// `root`: the root's entity (with "prefab"); `parts`: every entity of the
// instance by the prefab entity it copies (the root too). The entry, or
// nothing when the file is missing (the entities are then saved as they are).
inline std::optional<nlohmann::json> collapseOne(const nlohmann::json& root,
                                                 const std::map<uint64_t, const nlohmann::json*>& parts,
                                                 const Loader& load) {
    const std::string path = root[kFile].is_object() ? jsonread::readString(root[kFile], "path") : std::string{};
    const nlohmann::json* file = path.empty() || !load ? nullptr : load(path);
    const nlohmann::json* list = file ? entitiesOf(*file) : nullptr;
    if (!list) return std::nullopt;
    const uint64_t instance = idOf(root, "id");
    std::unordered_map<uint64_t, uint64_t> toFile;   // this instance's ids to the file's
    for (const nlohmann::json& pe : *list) {
        const uint64_t p = idOf(pe, "id");
        toFile[p == idOf((*list)[0], "id") ? instance : partId(instance, p)] = p;
    }
    nlohmann::json entry = {{"id", instance}, {kFile, {{"path", path}}}};
    if (const uint64_t pp = idOf(root, "parentId")) entry["parentId"] = pp;
    nlohmann::json ents = nlohmann::json::object(), removed = nlohmann::json::array();
    const uint64_t rootSource = idOf((*list)[0], "id");
    for (const nlohmann::json& pe : *list) {
        const uint64_t p = idOf(pe, "id");
        const auto found = parts.find(p);
        if (found == parts.end()) {
            if (p != rootSource) removed.push_back(p);
            continue;
        }
        nlohmann::json mine = *found->second;
        remapIds(mine, toFile);
        const Flat fm = flatten(mine), fp = flatten(pe);
        nlohmann::json set = nlohmann::json::object(), remove = nlohmann::json::array();
        for (const auto& [k, v] : fm) {
            const auto b = fp.find(k);
            if (b == fp.end()) { set[k] = v; continue; }
            if (auto d = diff(b->second, v)) set[k] = std::move(*d);
        }
        for (const auto& [k, v] : fp)
            if (!fm.count(k)) remove.push_back(k);
        if (p == rootSource)   // the root's place and name are always the copy's
            for (const char* k : {"transform", "name"})
                if (const auto o = fm.find(k); o != fm.end()) set[k] = o->second;
        if (set.empty() && remove.empty()) continue;
        nlohmann::json e = nlohmann::json::object();
        if (!set.empty()) e["set"] = std::move(set);
        if (!remove.empty()) e["remove"] = std::move(remove);
        ents[std::to_string(p)] = std::move(e);
    }
    nlohmann::json ov = nlohmann::json::object();
    if (!ents.empty()) ov["entities"] = std::move(ents);
    if (!removed.empty()) ov["removed"] = std::move(removed);
    if (!ov.empty()) entry[kOverrides] = std::move(ov);
    return entry;
}

// Every instance in the scene, collapsed in place: its root becomes its
// saved entry, its other entities go. An entity whose instance is gone (its
// root deleted) is saved as a plain entity.
inline void collapse(nlohmann::json& scene, const Loader& load) {
    if (!scene.is_object()) return;
    const auto it = scene.find("entities");
    if (it == scene.end() || !it->is_array()) return;
    std::map<uint64_t, std::map<uint64_t, const nlohmann::json*>> byInstance;
    bool any = false;
    for (const nlohmann::json& je : *it) {
        const auto part = je.is_object() ? je.find(kPart) : je.end();
        if (!je.is_object() || part == je.end()) continue;
        any = true;
        byInstance[idOf(*part, "root")][idOf(*part, "source")] = &je;
    }
    if (!any) return;
    std::map<uint64_t, std::optional<nlohmann::json>> entries;   // per instance root
    for (const nlohmann::json& je : *it) {
        if (!je.is_object() || !je.contains(kFile) || !je.contains(kPart)) continue;
        const uint64_t id = idOf(je, "id");
        if (idOf(je[kPart], "root") != id) continue;
        entries[id] = collapseOne(je, byInstance[id], load);
    }
    nlohmann::json out = nlohmann::json::array();
    for (const nlohmann::json& je : *it) {
        const auto part = je.is_object() ? je.find(kPart) : je.end();
        if (!je.is_object() || part == je.end()) { out.push_back(je); continue; }
        const uint64_t root = idOf(*part, "root");
        const auto e = entries.find(root);
        if (e != entries.end() && e->second) {
            if (idOf(je, "id") == root) out.push_back(*e->second);
            continue;   // a part: its instance's entry has it
        }
        // Not collapsed (no file, or no root): as it is, a plain entity if its
        // instance is gone.
        nlohmann::json plain = je;
        if (e == entries.end()) { plain.erase(kPart); plain.erase(kFile); }
        out.push_back(std::move(plain));
    }
    *it = std::move(out);
}

// ── Making one ──────────────────────────────────────────────────────────────
// A prefab file from a tree as a scene saves it (root first, parents before
// children). An entity that is already a part of the prefab being written
// keeps its prefab id (sources: its id in the tree to that id), so the
// overrides of the prefab's other copies still name it; the rest get new
// ones. References inside the tree move with the ids.
inline nlohmann::json make(const std::vector<nlohmann::json>& tree,
                           const std::unordered_map<uint64_t, uint64_t>& sources = {}) {
    std::unordered_map<uint64_t, uint64_t> toFile;
    for (const nlohmann::json& je : tree) {
        const uint64_t id = idOf(je, "id");
        const auto s = sources.find(id);
        toFile[id] = s != sources.end() ? s->second : freshId();
    }
    nlohmann::json list = nlohmann::json::array();
    for (size_t i = 0; i < tree.size(); ++i) {
        nlohmann::json je = unflatten(flatten(tree[i]));
        remapIds(je, toFile);
        je["id"] = toFile[idOf(tree[i], "id")];
        if (i > 0) je["parentId"] = toFile[idOf(tree[i], "parentId")];
        list.push_back(std::move(je));
    }
    return {{kFile, 1}, {"entities", std::move(list)}};
}

// ── Files ───────────────────────────────────────────────────────────────────
// Prefab files read from a project, each once. Forget a path after writing it.
class FileLoader {
public:
    explicit FileLoader(std::filesystem::path projectRoot) : m_root(std::move(projectRoot)) {}
    const nlohmann::json* operator()(const std::string& path) {
        if (const auto it = m_files.find(path); it != m_files.end()) return it->second ? &*it->second : nullptr;
        std::optional<nlohmann::json> j;
        try {
            std::ifstream f(m_root / path);
            if (f) {
                nlohmann::json parsed = jsonread::parseBounded(f);
                if (entitiesOf(parsed)) j = std::move(parsed);
            }
        } catch (const std::exception& e) {
            LOG_WARN("Prefab", "'%s' does not parse: %s", path.c_str(), e.what());
        }
        return (m_files[path] = std::move(j)) ? &*m_files[path] : nullptr;
    }
    void forget(const std::string& path) { m_files.erase(path); }
    Loader loader() { return [this](const std::string& p) { return (*this)(p); }; }

private:
    std::filesystem::path m_root;
    std::map<std::string, std::optional<nlohmann::json>> m_files;
};

// ── Identity: an instance names its file by uuid and path (WO-144) ─────────
// Saved as {"uuid": "...", "path": "assets/prefabs/Door.prefab"}. The uuid is
// the file's sidecar's (assetlib/sidecar.h), so a prefab moved or renamed
// with its sidecar is still found; the path is what it was last seen as, and
// what an instance saved before uuids has alone.

// The uuid in the sidecar of `rel` (project-relative), or "".
inline std::string fileUuid(const std::filesystem::path& projectRoot, const std::string& rel) {
    std::string u;
    return assetlib::readSidecarText(projectRoot / rel, u) == assetlib::SidecarRead::Ok ? u : std::string{};
}

// Before expand: each saved instance whose path no longer holds its uuid is
// pointed at the prefab that does, found among the project's sidecars (the
// project is walked once, and only when one is needed). An instance whose
// uuid is nowhere keeps its path, said. How many were re-pointed.
inline int resolveFiles(nlohmann::json& scene, const std::filesystem::path& projectRoot) {
    if (!scene.is_object() || projectRoot.empty()) return 0;
    const auto it = scene.find("entities");
    if (it == scene.end() || !it->is_array()) return 0;
    std::optional<std::map<std::string, std::string>> byUuid;   // uuid -> path, when first needed
    auto index = [&]() -> const std::map<std::string, std::string>& {
        if (byUuid) return *byUuid;
        byUuid.emplace();
        const std::string suffix = std::string(kExtension) + assetlib::kSidecarSuffix;
        std::error_code ec;
        std::filesystem::recursive_directory_iterator walk(
            projectRoot, std::filesystem::directory_options::skip_permission_denied, ec);
        for (; !ec && walk != std::filesystem::recursive_directory_iterator(); walk.increment(ec)) {
            const std::string name = walk->path().filename().string();
            if (walk->is_directory(ec)) {   // the cache and hidden folders (.git) hold no project prefab
                if (!name.empty() && name[0] == '.') walk.disable_recursion_pending();
                continue;
            }
            if (name.size() <= suffix.size() || name.compare(name.size() - suffix.size(), suffix.size(), suffix) != 0)
                continue;
            std::filesystem::path file = walk->path();
            file.replace_extension();   // the prefab beside it
            const std::string rel = file.lexically_relative(projectRoot).generic_string();
            if (const std::string u = fileUuid(projectRoot, rel); !u.empty() && std::filesystem::exists(file))
                byUuid->emplace(u, rel);
        }
        return *byUuid;
    };
    int moved = 0;
    for (nlohmann::json& je : *it) {
        if (!je.is_object() || je.contains(kPart)) continue;
        const auto f = je.find(kFile);
        if (f == je.end() || !f->is_object()) continue;
        const std::string uuid = jsonread::readString(*f, "uuid");
        const std::string path = jsonread::readString(*f, "path");
        if (uuid.empty() || fileUuid(projectRoot, path) == uuid) continue;
        const auto& idx = index();
        if (const auto at = idx.find(uuid); at != idx.end()) {
            LOG_INFO("Prefab", "'%s' is now '%s' (its uuid %s)", path.c_str(), at->second.c_str(), uuid.c_str());
            (*f)["path"] = at->second;
            ++moved;
        } else {
            LOG_WARN("Prefab", "no prefab in the project has uuid %s; instance %llu is read from '%s'",
                     uuid.c_str(), (unsigned long long)idOf(je, "id"), path.c_str());
        }
    }
    return moved;
}

// After collapse: each saved instance written with its file's uuid, where the
// file has a sidecar (a prefab not scanned yet has none until it is).
inline void stampFiles(nlohmann::json& scene, const std::filesystem::path& projectRoot) {
    if (!scene.is_object() || projectRoot.empty()) return;
    const auto it = scene.find("entities");
    if (it == scene.end() || !it->is_array()) return;
    for (nlohmann::json& je : *it) {
        if (!je.is_object() || je.contains(kPart)) continue;
        const auto f = je.find(kFile);
        if (f == je.end() || !f->is_object()) continue;
        if (const std::string u = fileUuid(projectRoot, jsonread::readString(*f, "path")); !u.empty())
            *f = {{"uuid", u}, {"path", (*f)["path"]}};
    }
}

// Every prefab file a scene's instances name (for a cook's staleness).
inline std::vector<std::string> pathsIn(const nlohmann::json& scene) {
    std::set<std::string> s;
    if (scene.is_object())
        if (const auto it = scene.find("entities"); it != scene.end() && it->is_array())
            for (const nlohmann::json& je : *it)
                if (je.is_object())
                    if (const auto f = je.find(kFile); f != je.end() && f->is_object()) {
                        const std::string p = jsonread::readString(*f, "path");
                        if (!p.empty()) s.insert(p);
                    }
    return {s.begin(), s.end()};
}

}  // namespace prefab
