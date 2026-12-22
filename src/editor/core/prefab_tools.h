#pragma once
// ── The editor's prefab commands, without a GUI (WO-126) ────────────────────
// assets/prefab.h is the format; this is what the editor does with it:
//   - create: the selection's tree written as a prefab file, and made an
//     instance of it in place;
//   - place: an instance of a prefab file put in the world, one undo step;
//   - apply: the selected instance's edits written to its file, then every
//     instance of the file rebuilt from it, each keeping what it changed;
//   - revert: the selected instance rebuilt from its file, keeping only its
//     place and name.
// An instance is rebuilt by writing its tree out as a scene does, collapsing
// it against the file it was made from, expanding that against the file as
// it is now, and loading the result in place of the old entities. Its ids are
// the same afterwards, so the undo stack still names them. Writing a file is
// not undone.
#include "core/json_read.h"
#include "components/entity_id_util.h"
#include "components/name.h"
#include "components/prefab_link.h"
#include "core/logger.h"
#include "editor/core/layout.h"
#include "editor/editor_state.h"
#include "assets/prefab.h"
#include "scene/scene_serializer.h"

#include <flecs.h>
#include <nlohmann/json.hpp>

#include <filesystem>
#include <fstream>
#include <string>
#include <unordered_map>
#include <vector>

namespace pfe {

// What loading and saving entities needs, as the editor has it.
struct Env {
    flecs::world&            w;
    EditorState&             ed;
    AssetRegistry&           meshes;
    AssetStorage             storage;
    SceneAssets              assets;
    PrimitiveLibrary*        primitives = nullptr;
    std::filesystem::path    projectRoot;
    assetlib::AssetRegistry* assetLib = nullptr;
    ClipLibrary*             clips = nullptr;
};

// The root of the instance `e` belongs to, or null when it belongs to none.
inline flecs::entity instanceRoot(flecs::world& w, flecs::entity e) {
    if (!e.is_alive()) return {};
    if (e.has<PrefabInstance>() && e.has<PrefabPart>() && e.get<PrefabPart>().root == EntitySerde::stableIdOf(e))
        return e;
    if (const PrefabPart* p = e.try_get<PrefabPart>()) {
        const flecs::entity r = findById(w, p->root);
        if (r.is_alive() && r.has<PrefabInstance>()) return r;
    }
    return {};
}

// `root` and everything under it, as a scene saves them, parents first.
inline std::vector<nlohmann::json> saveTree(Env& env, flecs::entity root) {
    assignMissingIds(env.w);
    std::vector<flecs::entity> tree{root};
    for (size_t i = 0; i < tree.size(); ++i) tree[i].children([&](flecs::entity c) { tree.push_back(c); });
    for (flecs::entity e : tree) ensureEntityId(e);
    const EntitySerde::SerdeContext ctx =
        SceneSerializer::diskSaveContext(env.meshes, env.assetLib, env.projectRoot, &env.assets);
    std::vector<nlohmann::json> out;
    for (flecs::entity e : tree) out.push_back(EntitySerde::saveEntity(e, ctx));
    return out;
}

// A scene's entities (already expanded) into the world. The entities made.
inline std::vector<flecs::entity> load(Env& env, const nlohmann::json& scene) {
    return SceneSerializer::loadEntities(scene, env.w, env.storage, env.assets, env.primitives, env.projectRoot,
                                         env.assetLib, env.clips);
}

inline bool writeFile(Env& env, const std::string& path, const nlohmann::json& file, std::string* why) {
    std::error_code ec;
    std::filesystem::create_directories((env.projectRoot / path).parent_path(), ec);
    std::ofstream f(env.projectRoot / path, std::ios::binary);
    f << jsonread::dumpSaved(file, 2, path);
    if (!f.good()) { if (why) *why = "could not write " + path; return false; }
    return true;
}

// The instance whose root is `root`, rebuilt: its tree through `edit` (a
// scene of its entities, expanded on the way in and out), loaded in place.
// The selection follows by id. The new root, or null.
template <class Edit>
flecs::entity rebuild(Env& env, flecs::entity root, Edit&& edit) {
    const uint64_t rootId = EntitySerde::stableIdOf(root);
    nlohmann::json scene = {{"entities", nlohmann::json::array()}};
    for (nlohmann::json& je : saveTree(env, root)) scene["entities"].push_back(std::move(je));
    edit(scene);
    const uint64_t selected = EntitySerde::stableIdOf(env.ed.selected);
    root.destruct();
    load(env, scene);
    if (selected && !env.ed.selected.is_alive()) env.ed.selected = findById(env.w, selected);
    env.ed.sceneDirty = true;
    return findById(env.w, rootId);
}

// A loader that answers `path` with `file` and reads anything else from the
// project.
inline prefab::Loader overriding(prefab::FileLoader& files, const std::string& path, const nlohmann::json& file) {
    return [&files, path, &file](const std::string& p) -> const nlohmann::json* { return p == path ? &file : files(p); };
}

// Every instance of `path` rebuilt: collapsed against `before`, expanded
// against `after`. How many.
inline int refresh(Env& env, const std::string& path, const nlohmann::json& before, const nlohmann::json& after) {
    std::vector<flecs::entity> roots;
    env.w.each([&](flecs::entity e, const PrefabInstance& pi) {
        if (pi.path == path && instanceRoot(env.w, e) == e) roots.push_back(e);
    });
    prefab::FileLoader files(env.projectRoot);
    const prefab::Loader was = overriding(files, path, before), now = overriding(files, path, after);
    for (flecs::entity r : roots)
        rebuild(env, r, [&](nlohmann::json& scene) {
            prefab::collapse(scene, was);
            prefab::expand(scene, now);
        });
    return (int)roots.size();
}

// The root's place and name, as overrides of the file's root.
inline nlohmann::json rootOverrides(const nlohmann::json& file, const nlohmann::json& transform,
                                    const std::string& name) {
    const uint64_t rootSource = prefab::idOf(file["entities"][0], "id");
    nlohmann::json set = {{"name", name}};
    if (!transform.is_null()) set["transform"] = transform;
    return {{"entities", {{std::to_string(rootSource), {{"set", set}}}}}};
}

inline std::string fileName(std::string name) {
    for (char& c : name)
        if (c == '/' || c == '\\' || c == ':' || c == '*' || c == '?' || c == '"' || c == '<' || c == '>' || c == '|')
            c = '_';
    return name.empty() ? std::string("Prefab") : name;
}

// ── Create ──────────────────────────────────────────────────────────────────
// The selection's tree as assets/prefabs/<its name>.prefab (numbered if the
// name is taken), and the selection an instance of it. The file's path.
inline std::string create(Env& env, std::string* why = nullptr) {
    const flecs::entity sel = env.ed.selected;
    auto fail = [why](const char* w) { if (why) *why = w; return std::string{}; };
    if (env.ed.playing()) return fail("stop Play first");
    if (!sel.is_alive()) return fail("nothing selected");
    if (sel.has<PrefabPart>()) return fail("already part of a prefab's instance: Apply to Prefab writes its edits");
    if (env.projectRoot.empty()) return fail("no project");
    const std::vector<nlohmann::json> tree = saveTree(env, sel);
    const Name* n = sel.try_get<Name>();
    const std::string base = "assets/prefabs/" + fileName(n ? n->value : std::string("Prefab"));
    std::string path = base + prefab::kExtension;
    for (int i = 2; std::filesystem::exists(env.projectRoot / path); ++i)
        path = base + " " + std::to_string(i) + prefab::kExtension;
    const nlohmann::json file = prefab::make(tree);
    if (!writeFile(env, path, file, why)) return {};
    // The selection becomes an instance of the file, where it is.
    rebuild(env, sel, [&](nlohmann::json& scene) {
        const nlohmann::json& r = tree[0];
        nlohmann::json entry = {{"id", prefab::idOf(r, "id")}, {prefab::kFile, {{"path", path}}},
                                {prefab::kOverrides, rootOverrides(file, r.value("transform", nlohmann::json()),
                                                                   r.value("name", std::string()))}};
        if (const uint64_t p = prefab::idOf(r, "parentId")) entry["parentId"] = p;
        scene = {{"entities", nlohmann::json::array({entry})}};
        prefab::expand(scene, [&](const std::string& p) { return p == path ? &file : nullptr; });
    });
    LOG_SUCCESS("Prefab", "Created %s", path.c_str());
    return path;
}

// ── Place ───────────────────────────────────────────────────────────────────
// An instance of the prefab at `path` (project-relative), its root at `at`
// (else where the file has it), named apart, selected. One undo step.
inline flecs::entity place(Env& env, const std::string& path, const bx::Vec3* at, std::string* why = nullptr) {
    auto fail = [why](std::string w) { if (why) *why = std::move(w); return flecs::entity{}; };
    if (env.ed.playing()) return fail("stop Play first");
    prefab::FileLoader files(env.projectRoot);
    const nlohmann::json* file = files(path);
    if (!file) return fail(path + " is not a prefab");
    const nlohmann::json& root = (*file)["entities"][0];
    nlohmann::json transform = root.value("transform", nlohmann::json::object());
    if (at) transform["position"] = {at->x, at->y, at->z};
    const std::string name = lay::uniqueName(env.w, root.value("name", std::string("Prefab")));
    nlohmann::json scene = {{"entities", nlohmann::json::array({{{"id", generateEntityId()},
                                                                 {prefab::kFile, {{"path", path}}},
                                                                 {prefab::kOverrides, rootOverrides(*file, transform, name)}}})}};
    prefab::expand(scene, files.loader());
    const std::vector<flecs::entity> made = load(env, scene);
    if (made.empty() || !made[0].is_alive()) return fail("nothing was made");
    env.ed.undoStack.pushEntityAdd(made[0], "Place");
    env.ed.selected = made[0];
    env.ed.sceneDirty = true;
    return made[0];
}

// ── Apply ───────────────────────────────────────────────────────────────────
// The selected instance as its file: its edits, its added entities, its
// deleted ones. Then every instance of the file has them, under its own
// overrides. How many instances were rebuilt (-1: none, see why).
inline int apply(Env& env, std::string* why = nullptr) {
    auto fail = [why](const char* w) { if (why) *why = w; return -1; };
    if (env.ed.playing()) return fail("stop Play first");
    const flecs::entity root = instanceRoot(env.w, env.ed.selected);
    if (!root) return fail("the selection is not part of a prefab's instance");
    const std::string path = root.get<PrefabInstance>().path;
    prefab::FileLoader files(env.projectRoot);
    const nlohmann::json* found = files(path);
    if (!found) return fail("its prefab file is missing");
    const nlohmann::json before = *found;
    const uint64_t rootId = EntitySerde::stableIdOf(root);
    const std::vector<nlohmann::json> tree = saveTree(env, root);
    std::unordered_map<uint64_t, uint64_t> sources;   // the instance's ids to the file's
    for (const nlohmann::json& je : tree)
        if (const auto p = je.find(prefab::kPart); p != je.end() && prefab::idOf(*p, "root") == rootId)
            sources[prefab::idOf(je, "id")] = prefab::idOf(*p, "source");
    const nlohmann::json after = prefab::make(tree, sources);
    if (!writeFile(env, path, after, why)) return -1;
    const int n = refresh(env, path, before, after);
    LOG_SUCCESS("Prefab", "Applied to %s: %d instance(s)", path.c_str(), n);
    return n;
}

// ── Revert ──────────────────────────────────────────────────────────────────
// The selected instance as its file has it, keeping its place and name.
inline bool revert(Env& env, std::string* why = nullptr) {
    auto fail = [why](const char* w) { if (why) *why = w; return false; };
    if (env.ed.playing()) return fail("stop Play first");
    const flecs::entity root = instanceRoot(env.w, env.ed.selected);
    if (!root) return fail("the selection is not part of a prefab's instance");
    const std::string path = root.get<PrefabInstance>().path;
    prefab::FileLoader files(env.projectRoot);
    const nlohmann::json* file = files(path);
    if (!file) return fail("its prefab file is missing");
    const Transform t = root.get<Transform>();
    const std::string name = root.has<Name>() ? root.get<Name>().value : std::string{};
    rebuild(env, root, [&](nlohmann::json& scene) {
        prefab::collapse(scene, files.loader());
        for (nlohmann::json& je : scene["entities"])
            if (je.contains(prefab::kFile) && !je.contains(prefab::kPart)) {
                const nlohmann::json tf = {{"position", {t.position.x, t.position.y, t.position.z}},
                                           {"rotation", {t.rotation.x, t.rotation.y, t.rotation.z, t.rotation.w}},
                                           {"scale", {t.scale.x, t.scale.y, t.scale.z}}};
                je[prefab::kOverrides] = rootOverrides(*file, tf, name);
            }
        prefab::expand(scene, files.loader());
    });
    LOG_SUCCESS("Prefab", "Reverted to %s", path.c_str());
    return true;
}

}  // namespace pfe
