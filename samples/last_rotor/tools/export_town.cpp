// ── last_rotor_export_town — the town square, written out as an editor project ─
//
//   last_rotor_export_town <project dir>
//
// The town square is built in code (level.cpp) when Play starts on a scene with
// no rotor.PlayerSpawn. This runs that code once, headless, and saves what it
// built as a scene the editor opens and edits:
//
//   <dir>/project.json                     the kit, by a path relative to <dir>
//   <dir>/assets/materials/<look>.material one per look, the colours the game made
//   <dir>/scenes/town_square.scene         the blocks, lamps, moon, title camera
//                                          and the player and zombie spawns
//
// The looks are made in code with no name, and a scene names its materials, so
// each look is named here by what the town uses it for (kLooks) and written as
// a .material on the engine's standard shader ("standard.shader", found among
// the engine's shaders when the project has none) with the game's values.
// The scene carries the game's own markers, so Play on it starts "the scene's
// area" and the town is never built twice. The game's code marks what it makes
// as made (never saved); this program takes the mark off the town, which it
// keeps, and drops the rest.
//
// Not the game: it links the engine and the editor's session (the scene saver
// is theirs). The committed project (samples/last_rotor/project) is this
// program's output, and last_rotor_town_export (--check) checks it still is.
#include "assets/cookers/cook_service.h"
#include "components/made.h"
#include "editor/core/session.h"
#include "render/material.h"
#include "render/material_registry.h"
#include "runtime/platform/headless_platform.h"
#include "runtime/runtime.h"
#include "scene/scene_serializer.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <set>
#include <string>

#include <nlohmann/json.hpp>

namespace fs = std::filesystem;

namespace {

// Which look each of the town's things wears, by the name level.cpp gives it.
struct LookOf { const char* prefix; const char* look; };
constexpr LookOf kLooks[] = {
    {"Ground", "asphalt"}, {"Wall ", "brick"}, {"House", "plaster"}, {"Car", "rust"}, {"Bus", "rust"},
    {"Lamp Post", "rust"}, {"Crate", "wood"}, {"Bulb", "bulb"},
};
// The town's things; anything else in the played world (the player, the
// zombies, the baked navigation) is the game's, made at Play.
constexpr const char* kTown[] = {"Ground", "Wall ", "House", "Car", "Bus", "Crate", "Lamp", "Bulb",
                                 "Moon", "Title Camera", "Player Spawn", "Zombie Spawn"};

bool startsWith(const std::string& s, const char* p) { return s.rfind(p, 0) == 0; }

const char* lookFor(const std::string& name) {
    for (const LookOf& l : kLooks)
        if (startsWith(name, l.prefix)) return l.look;
    return nullptr;
}

bool inTown(const std::string& name) {
    for (const char* t : kTown)
        if (startsWith(name, t)) return true;
    return false;
}

std::string num(float v) {
    char b[32];
    std::snprintf(b, sizeof b, "%g", v);
    return b;
}

int exportTo(const fs::path& root) {
    fs::create_directories(root / "assets" / "materials");
    fs::create_directories(root / "scenes");
    // Both canonical: a temporary folder on macOS is /var, which is
    // /private/var, and a relative path between the two spellings is wrong.
    std::error_code ec;
    const fs::path kit = fs::weakly_canonical(LAST_ROTOR_KIT, ec);
    const fs::path here = fs::weakly_canonical(root, ec);
    // Relative where there is a way there; on Windows the kit (D:\a\...) and
    // the temporary folder (C:\Users\...) are on two drives, relative() is
    // empty, and project.json named no kit (WO-157). Absolute then.
    fs::path module = fs::relative(kit, here, ec);
    if (ec || module.empty()) module = kit;
    {
        std::ofstream f(root / "project.json");
        f << "{\n  \"name\": \"The Last Rotor\",\n  \"assetRoot\": \"assets\",\n"
          << "  \"lastScene\": \"scenes/town_square.scene\",\n"
          // The game is fullscreen only (main.cpp's window): the Game View
          // shows the monitor's screen, and a game made from the project
          // opens that way (engGetProjectWindowDesc).
          << "  \"window\": {\"mode\": \"borderless_fullscreen\", \"userModeChange\": false},\n"
          << "  \"kits\": [{\"name\": \"last_rotor\", \"module\": \""
          << module.generic_string() << "\"}]\n}\n";
    }
    // An empty scene to open, so Play builds the town.
    std::ofstream(root / "scenes" / "town_square.scene") << "{\"version\":1,\"entities\":[]}\n";

    EngineRuntime rt;
    EngineConfig cfg;
    cfg.projectRoot = root;
    cfg.defaultScene = false;
    cfg.openAssetDatabase = false;
    if (!rt.init(cfg, std::make_unique<HeadlessPlatform>()) || !rt.hasProject()) {
        std::fprintf(stderr, "export_town: %s did not open as a project\n", root.string().c_str());
        return 1;
    }
    int status = 0;
    {
        EditorSession s(rt, nullptr);
        s.setProjectRoot(rt.project().projectRoot);
        s.init();
        s.play();
        if (!s.playing()) {
            std::fprintf(stderr, "export_town: Play did not start (is the kit built?)\n");
            rt.shutdown();
            return 1;
        }
        flecs::world& w = rt.simWorld();

        // Name each look, and keep only the town.
        std::map<uint32_t, std::string> names;   // material handle -> look
        std::vector<flecs::entity> drop, keep;
        w.each([&](flecs::entity e, const Name& n) {
            if (!e.has<Transform>()) return;
            if (!inTown(n.value)) { drop.push_back(e); return; }
            keep.push_back(e);
            const MeshRenderer* mr = e.try_get<MeshRenderer>();
            if (!mr || !mr->materialOverride.valid()) return;
            const char* look = lookFor(n.value);
            if (!look) {
                std::fprintf(stderr, "export_town: \"%s\" wears a look with no name here (kLooks)\n", n.value.c_str());
                status = 1;
                return;
            }
            auto [it, fresh] = names.emplace(mr->materialOverride.id, look);
            if (!fresh && it->second != look) {
                std::fprintf(stderr, "export_town: one material is both %s and %s\n", it->second.c_str(), look);
                status = 1;
            }
        });
        for (flecs::entity e : drop) e.destruct();
        // The game's code made the town (Made: a save leaves it out); written
        // out, it is the scene's own from here on, authored.
        for (flecs::entity e : keep) e.remove<Made>();
        if (names.empty()) {
            std::fprintf(stderr, "export_town: Play built no town (did the kit load? %s)\n", kit.string().c_str());
            status = 1;
        }

        // The looks, as materials on the standard shader.
        std::set<std::string> written;
        for (const auto& [index, look] : names) {
            MaterialHandle h;
            h.id = index;
            const Material* m = rt.ctx().materials.getMaterial(h);
            if (!m) { std::fprintf(stderr, "export_town: the %s material is gone\n", look.c_str()); status = 1; continue; }
            Material copy = *m;
            const float* c = copy.baseColorFactor();
            const float* r = copy.roughness();
            const float* mt = copy.metallic();
            if (!c || !r || !mt || !written.insert(look).second) continue;
            const fs::path file = root / "assets" / "materials" / (look + ".material");
            std::ofstream f(file);
            f << "{\n  \"name\": \"" << look << "\",\n"
              << "  \"shader\": \"standard.shader\",\n"
              << "  \"parameters\": {\n"
              << "    \"baseColorFactor\": [" << num(c[0]) << ", " << num(c[1]) << ", " << num(c[2]) << ", "
              << num(c[3]) << "],\n"
              << "    \"roughness\": " << num(*r) << ",\n"
              << "    \"metallic\": " << num(*mt) << "\n  }\n}\n";
        }

        rt.fitBodiesToMeshes(w);
        SceneAssets sa;
        sa.materialName = [&](MaterialHandle h) -> std::string {
            const auto it = names.find(h.id);
            return it == names.end() ? std::string{} : it->second;
        };
        const fs::path scene = root / "scenes" / "town_square.scene";
        if (!SceneSerializer::save(scene, w, rt.ctx().assets, nullptr, root, &sa)) status = 1;
        s.stop();
        std::printf("export_town: %zu looks, the town -> %s\n", written.size(), scene.string().c_str());
    }
    rt.shutdown();
    return status;
}

// What has to match between two exports: the scene with its random entity
// ids taken out, each material's name and values, and project.json's window.
// Not the kit's path nor a material's shader path, which are relative to
// where the project is.
nlohmann::json comparable(const fs::path& root, std::string& why) {
    nlohmann::json out;
    {
        std::ifstream pf(root / "project.json");
        const nlohmann::json pj = nlohmann::json::parse(pf, nullptr, false);
        if (pj.is_discarded()) { why = "project.json does not parse"; return out; }
        out["window"] = pj.value("window", nlohmann::json());
    }
    std::ifstream sf(root / "scenes" / "town_square.scene");
    if (!sf) { why = "no scenes/town_square.scene"; return out; }
    nlohmann::json scene = nlohmann::json::parse(sf, nullptr, false);
    if (scene.is_discarded()) { why = "the scene does not parse"; return out; }
    for (auto& e : scene["entities"]) e.erase("id");
    // In a fixed order of their own: a saved scene is sorted by id (WO-142),
    // and an export makes new ids, so its order is not the committed one.
    // The town has no parent links to keep (an entity's parentId would need
    // mapping, not erasing). By the rounded text, so a float's last bit
    // (another C library's sin) cannot reorder them.
    if (scene["entities"].is_array()) {
        auto key = [](const nlohmann::json& e) {
            std::string k = e.value("name", std::string()) + "|";
            if (const auto t = e.find("transform"); t != e.end() && t->contains("position"))
                for (const auto& v : (*t)["position"]) k += std::to_string((long long)std::llround(v.get<double>() * 100)) + ",";
            return k;
        };
        std::stable_sort(scene["entities"].begin(), scene["entities"].end(),
                         [&](const nlohmann::json& a, const nlohmann::json& b) { return key(a) < key(b); });
    }
    out["scene"] = scene;
    const fs::path mats = root / "assets" / "materials";
    std::error_code ec;
    for (const auto& f : fs::directory_iterator(mats, ec)) {
        if (f.path().extension() != ".material") continue;   // a sidecar (.material.asset) is identity, not a look
        std::ifstream mf(f.path());
        nlohmann::json m = nlohmann::json::parse(mf, nullptr, false);
        if (m.is_discarded()) { why = f.path().filename().string() + " does not parse"; return out; }
        out["materials"][f.path().filename().string()] = {{"name", m["name"]}, {"parameters", m["parameters"]}};
    }
    return out;
}

// Equal but for float rounding: the town's rotations come from atan2, sin and
// cos, whose last bit differs between C libraries (glibc, Apple's), so an
// export on Linux is not byte for byte the one committed from a Mac. Numbers
// agree within 1e-5 of their size; everything else exactly. `at` gets the
// first place they differ.
bool sameTown(const nlohmann::json& a, const nlohmann::json& b, std::string& at, const std::string& path = "") {
    if (a.is_number() && b.is_number()) {
        const double x = a.get<double>(), y = b.get<double>();
        if (std::fabs(x - y) <= 1e-5 * std::max(1.0, std::max(std::fabs(x), std::fabs(y)))) return true;
        at = path + ": " + a.dump() + " here, " + b.dump() + " committed";
        return false;
    }
    if (a.type() != b.type() || a.size() != b.size()) {
        at = (path.empty() ? "/" : path) + ": " + a.dump().substr(0, 80) + " here, " + b.dump().substr(0, 80) + " committed";
        return false;
    }
    if (a.is_object()) {
        for (auto it = a.begin(); it != a.end(); ++it) {
            if (!b.contains(it.key())) { at = path + "/" + it.key() + ": not in the committed copy"; return false; }
            if (!sameTown(it.value(), b[it.key()], at, path + "/" + it.key())) return false;
        }
        return true;
    }
    if (a.is_array()) {
        for (size_t i = 0; i < a.size(); ++i)
            if (!sameTown(a[i], b[i], at, path + "/" + std::to_string(i))) return false;
        return true;
    }
    if (a != b) { at = path + ": " + a.dump() + " here, " + b.dump() + " committed"; return false; }
    return true;
}

// --check <committed dir>: export afresh, then the committed project must be
// what it wrote, and every block must keep its mesh.
int check(const fs::path& committed) {
    const fs::path fresh = fs::temp_directory_path() / "last_rotor_town_export";
    fs::remove_all(fresh);
    if (exportTo(fresh) != 0) return 1;
    std::string why;
    const nlohmann::json a = comparable(fresh, why);
    if (!why.empty()) { std::fprintf(stderr, "export_town: the fresh export: %s\n", why.c_str()); return 1; }
    int meshes = 0, kept = 0;
    for (const auto& e : a["scene"]["entities"])
        if (e.contains("meshRenderer")) {
            ++meshes;
            kept += e["meshRenderer"].value("path", std::string{}).rfind("engine://primitive/", 0) == 0;
        }
    if (meshes == 0 || kept != meshes) {
        std::fprintf(stderr, "export_town: %d of %d of the town's meshes saved with their primitive (BUG-0266)\n",
                     kept, meshes);
        return 1;
    }
    const nlohmann::json b = comparable(committed, why);
    if (!why.empty()) { std::fprintf(stderr, "export_town: %s: %s\n", committed.string().c_str(), why.c_str()); return 1; }
    if (std::string at; !sameTown(a, b, at)) {
        std::fprintf(stderr, "export_town: %s is not what the town builds now (level.cpp or the looks changed?)\n"
                             "  first difference: %s\n"
                             "  Run: last_rotor_export_town %s   and commit what it writes.\n",
                     committed.string().c_str(), at.c_str(), committed.string().c_str());
        return 1;
    }
    // The committed scene, opened as the editor opens it (a copy, so nothing
    // is cooked into the repository): every block wears its look by name.
    const fs::path opened = fs::temp_directory_path() / "last_rotor_town_open";
    fs::remove_all(opened);
    fs::copy(committed, opened, fs::copy_options::recursive);
    fs::remove_all(opened / ".cache");
    // As the editor does on a first open: the scene loads before anything is
    // cooked, so no name resolves yet. Saved now, each must still be there
    // (BUG-0267); cooked, each must come to wear its look.
    int worn = 0, named = 0;
    {
        EngineRuntime rt;
        EngineConfig cfg;
        cfg.projectRoot = opened;
        cfg.defaultScene = false;
        if (!rt.init(cfg, std::make_unique<HeadlessPlatform>()) || !rt.hasProject()) {
            std::fprintf(stderr, "export_town: the committed project does not open\n");
            return 1;
        }
        {
            const fs::path cache = opened / ".cache";
            CookService cook(cache / "registry.db", rt.project().projectRoot, rt.project().assetsRoot, cache);
            cook.setScenePacker(EntitySerde::scenePacker());
            EditorSession s(rt, nullptr);
            s.setRegistry(&rt.assetLib());
            s.setProjectRoot(rt.project().projectRoot);
            s.setCookService(&cook);
            s.init();
            s.setProject(rt.project());
            s.saveScene();
            std::ifstream sf(opened / "scenes" / "town_square.scene");
            const nlohmann::json saved = nlohmann::json::parse(sf, nullptr, false);
            if (!saved.is_discarded())
                for (const auto& e : saved["entities"])
                    if (e.contains("meshRenderer") && e["meshRenderer"].contains("material")) ++named;
            const CookService::RunSummary rs = cook.cookOnce();
            if (rs.failed) std::fprintf(stderr, "export_town: %d of the committed project's assets failed to cook\n", rs.failed);
            for (int i = 0; i < 31; ++i) {
                float dt = 1.0f / 60.0f;
                rt.frameBegin(dt);
                s.tickHidden(dt, true);
            }
            rt.ctx().ecs.each([&](flecs::entity, const MeshRenderer& mr) {
                if (mr.materialOverride.valid() && !rt.ctx().assetService->materialNameOf(mr.materialOverride).empty())
                    ++worn;
            });
        }
        rt.shutdown();
    }
    if (named != meshes) {
        std::fprintf(stderr, "export_town: saved before its materials cooked, %d of %d meshes kept their material "
                             "(BUG-0267)\n", named, meshes);
        return 1;
    }
    if (worn != meshes) {
        std::fprintf(stderr, "export_town: opened, %d of the town's %d meshes wear their look\n", worn, meshes);
        return 1;
    }
    std::printf("export_town: %s is the town as the game builds it (%d meshes, %zu materials)\n",
                committed.string().c_str(), meshes, b["materials"].size());
    return 0;
}

}  // namespace

int main(int argc, char** argv) {
    if (argc == 3 && std::strcmp(argv[1], "--check") == 0) return check(fs::absolute(argv[2]).lexically_normal());
    if (argc != 2) {
        std::fprintf(stderr, "usage: last_rotor_export_town <project dir>\n"
                             "       last_rotor_export_town --check <committed project dir>\n");
        return 2;
    }
    return exportTo(fs::absolute(argv[1]).lexically_normal());
}
