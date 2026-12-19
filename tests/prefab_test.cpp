// ── prefab_test — a tree placed many times (WO-126, assets/prefab.h) ─────────
// The format's round trips, then the real paths:
//   1. making a prefab from a tree: new ids, parents and references moved
//   2. expanding a saved instance: ids the same on every load, parents, marks
//   3. collapsing it again: only what the copy changed, field by field
//   4. an edit to the file reaches the copy, under the copy's own fields
//   5. components added and removed, entities deleted
//   6. a missing file: the instance is kept as saved
//   7. SceneSerializer::save / loadAsync: two instances in a world, one edited
//   8. the cook: the game loads the instances expanded, and a newer prefab
//      makes the cooked scene stale
//   9. a file that is not a tree with its parents first (self-parented, a
//      cycle, a child before its parent) is refused, so the instance is kept
//      as saved and a deletion cannot leave an entity behind (BUG-0271)
//  10. by uuid (WO-144): a save writes each instance's file uuid beside its
//      path; the prefab moved and renamed with its sidecar outside the editor
//      still loads and cooks; a uuid no prefab has falls back to the path
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <map>
#include <string>

#include <flecs.h>
#include <nlohmann/json.hpp>

#include "assets/cookers/scene/scene_cooker.h"
#include "components/light.h"
#include "components/meta_registry.h"
#include "components/prefab_link.h"
#include "runtime/sim_classification.h"
#include "runtime/sim_hash.h"
#include "runtime/services/asset_service.h"
#include "runtime/services/scene_service.h"
#include "assets/prefab.h"
#include "scene/scene_serializer.h"

static int g_failures = 0;
#define CHECK(c, ...) do { if(!(c)){std::printf("  FAIL  " __VA_ARGS__);std::printf("  (line %d)\n", __LINE__);++g_failures;} \
                           else {std::printf("  ok    " __VA_ARGS__);std::printf("\n");} } while(0)

namespace fs = std::filesystem;
using nlohmann::json;

namespace {

// Ids as the engine makes them: 64 random bits (well above 2^32).
constexpr uint64_t kDoor = 0x9000000000000001ull, kFrame = 0x9000000000000002ull,
                   kLamp = 0x9000000000000003ull, kKnob = 0x9000000000000004ull;

json tf(float x, float y = 0, float z = 0) {
    return {{"position", {x, y, z}}, {"rotation", {0.0, 0.0, 0.0, 1.0}}, {"scale", {1.0, 1.0, 1.0}}};
}
json light(double intensity, double range = 10.0) {
    // Every field, as the editor writes a prefab: a field the file lacks is
    // the copy's own (its value comes from the copy, not the file).
    return {{"type", 1}, {"color", {1.0, 0.5, 0.25}}, {"intensity", intensity}, {"range", range},
            {"spotInner", 25.0}, {"spotOuter", 35.0}, {"castShadows", false}, {"useTemperature", false},
            {"temperatureK", 6500.0}};
}

// A door: a frame under it, a lamp under the frame (which names the door it
// lights: a reference), a knob under the frame.
json doorFile() {
    return {{"prefab", 1},
            {"entities", json::array({
                {{"id", kDoor}, {"name", "Door"}, {"transform", tf(0)}},
                {{"id", kFrame}, {"parentId", kDoor}, {"name", "Frame"}, {"transform", tf(0, 1)}},
                {{"id", kLamp}, {"parentId", kFrame}, {"name", "Lamp"}, {"transform", tf(0, 2)},
                 {"light", light(3.0)}, {"reflected", {{"game.Lights", {{"target", kDoor}}}}}},
                {{"id", kKnob}, {"parentId", kFrame}, {"name", "Knob"}, {"transform", tf(0.4f, 1)}},
            })}};
}

const json* byId(const json& scene, uint64_t id) {
    for (const json& e : scene["entities"])
        if (prefab::idOf(e, "id") == id) return &e;
    return nullptr;
}

}  // namespace

int main() {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    std::printf("prefab_test\n");
    json file = doorFile();
    prefab::Loader load = [&](const std::string& p) -> const json* {
        return p == "assets/prefabs/Door.prefab" ? &file : nullptr;
    };
    const uint64_t inst = 0x5000000000000077ull;
    auto entry = [&](uint64_t id, json overrides = json()) {
        json e = {{"id", id}, {"prefab", {{"path", "assets/prefabs/Door.prefab"}}}};
        if (!overrides.is_null()) e["prefabOverrides"] = overrides;
        return e;
    };

    std::printf("1. making one\n");
    {
        // A tree as the scene saves it: ids of the scene, the lamp naming the root.
        std::vector<json> tree = {
            {{"id", 0x7000000000000001ull}, {"name", "Gate"}, {"transform", tf(5)},
             {"prefabPart", {{"root", 1}, {"source", 2}}}},
            {{"id", 0x7000000000000002ull}, {"parentId", 0x7000000000000001ull}, {"name", "Light"},
             {"light", light(1.0)}, {"reflected", {{"game.Lights", {{"target", 0x7000000000000001ull}}}}}},
        };
        const json made = prefab::make(tree);
        std::string why;
        const json* list = prefab::entitiesOf(made, &why);
        CHECK(list && list->size() == 2, "a prefab of two entities (%s)", why.c_str());
        if (list) {
            const uint64_t r = prefab::idOf((*list)[0], "id"), c = prefab::idOf((*list)[1], "id");
            CHECK(r != 0x7000000000000001ull && c != 0x7000000000000002ull, "with ids of its own");
            CHECK(prefab::idOf((*list)[1], "parentId") == r && !(*list)[0].contains("parentId"),
                  "the child under the root, the root under nothing");
            CHECK((*list)[1]["reflected"]["game.Lights"]["target"] == r, "the reference moved with the root's id");
            CHECK(!(*list)[0].contains("prefabPart"), "no marks of an instance in the file");
        }
    }

    std::printf("2. expanding\n");
    json scene = {{"entities", json::array({entry(inst), {{"id", 42}, {"name", "Ground"}}})}};
    prefab::expand(scene, load);
    CHECK(scene["entities"].size() == 5, "the entry became its 4 entities, beside the ground (%zu)",
          scene["entities"].size());
    const uint64_t frame = prefab::partId(inst, kFrame), lamp = prefab::partId(inst, kLamp);
    {
        const json* r = byId(scene, inst);
        const json* l = byId(scene, lamp);
        CHECK(r && (*r)["prefab"]["path"] == "assets/prefabs/Door.prefab" && (*r)["prefabPart"]["source"] == kDoor,
              "the root has the instance's id, its file, and which entity it copies");
        CHECK(l && prefab::idOf(*l, "parentId") == frame && (*l)["prefabPart"]["root"] == inst,
              "the lamp under the frame's copy, marked as this instance's");
        CHECK(l && (*l)["reflected"]["game.Lights"]["target"] == inst, "its reference names this instance's door");
        json again = {{"entities", json::array({entry(inst)})}};
        prefab::expand(again, load);
        CHECK(byId(again, lamp) != nullptr, "the same ids on every load");
        json other = {{"entities", json::array({entry(inst + 1)})}};
        prefab::expand(other, load);
        CHECK(!byId(other, lamp), "and another instance's are different");
        json twice = scene;
        prefab::expand(twice, load);
        CHECK(twice == scene, "an expanded scene is left alone");
    }

    std::printf("3. collapsing\n");
    {
        json saved = scene;
        prefab::collapse(saved, load);
        CHECK(saved["entities"].size() == 2, "back to one entry beside the ground");
        const json* e = byId(saved, inst);
        const json ents = e ? e->value("prefabOverrides", json::object()).value("entities", json::object()) : json();
        CHECK(e && ents.size() == 1 && ents.contains(std::to_string(kDoor)) &&
                  ents[std::to_string(kDoor)]["set"].contains("transform"),
              "an untouched copy keeps only its root's place and name");
    }
    // The copy's lamp brighter, read and written as floats are.
    for (json& e : scene["entities"])
        if (prefab::idOf(e, "id") == lamp) {
            e["light"]["intensity"] = 5.0;
            e["light"]["range"] = (double)(float)10.0;   // unchanged, as a float
        }
    {
        json saved = scene;
        prefab::collapse(saved, load);
        const json o = (*byId(saved, inst))["prefabOverrides"]["entities"][std::to_string(kLamp)];
        CHECK(o == json({{"set", {{"light", {{"intensity", 5.0}}}}}}),
              "a field changed on a part: that field alone (%s)", o.dump().c_str());

        std::printf("4. the file edited\n");
        file["entities"][2]["light"]["color"] = {0.0, 1.0, 0.0};
        file["entities"][2]["light"]["intensity"] = 1.0;
        json reloaded = saved;
        prefab::expand(reloaded, load);
        const json* l = byId(reloaded, lamp);
        CHECK(l && (*l)["light"]["color"] == json({0.0, 1.0, 0.0}), "the file's new colour reaches the copy");
        CHECK(l && (*l)["light"]["intensity"] == 5.0, "its own intensity stays");
        file = doorFile();
    }

    std::printf("5. added, removed, deleted\n");
    {
        json s = scene;
        json out = json::array();
        for (json e : s["entities"]) {
            const uint64_t id = prefab::idOf(e, "id");
            if (id == frame) e["spinner"] = {{"speedYaw", 1.0}, {"speedPitch", 0.0}};   // added
            if (id == lamp) e.erase("light");                                           // removed
            if (id == prefab::partId(inst, kKnob)) continue;                            // deleted
            out.push_back(e);
        }
        s["entities"] = out;
        json saved = s;
        prefab::collapse(saved, load);
        const json ov = (*byId(saved, inst))["prefabOverrides"];
        CHECK(ov["entities"][std::to_string(kFrame)]["set"].contains("spinner"), "a component added: kept whole");
        CHECK(ov["entities"][std::to_string(kLamp)]["remove"] == json({"light"}), "a component removed: named");
        CHECK(ov["removed"] == json({kKnob}), "an entity deleted: named");
        prefab::expand(saved, load);
        CHECK(saved["entities"].size() == 4 && !byId(saved, prefab::partId(inst, kKnob)) &&
                  !(*byId(saved, lamp)).contains("light") && (*byId(saved, frame)).contains("spinner"),
              "and loaded back as it was left");
        json gone = {{"entities", json::array({entry(inst, {{"removed", {kFrame}}})})}};
        prefab::expand(gone, load);
        CHECK(gone["entities"].size() == 1, "deleting the frame takes the lamp and knob under it");
    }

    std::printf("6. a missing file\n");
    {
        json s = {{"entities", json::array({{{"id", 9}, {"prefab", {{"path", "assets/prefabs/Gone.prefab"}}},
                                             {"prefabOverrides", {{"removed", {1}}}}}})}};
        const json before = s;
        prefab::expand(s, load);
        CHECK(s == before, "not expanded: kept as saved");
        prefab::collapse(s, load);
        CHECK(s == before, "and saved back unchanged");
    }

    // ── The real paths ──────────────────────────────────────────────────────
    const fs::path root = fs::temp_directory_path() / "engine_prefab_test";
    fs::remove_all(root);
    fs::create_directories(root / "assets" / "prefabs");
    fs::create_directories(root / "scenes");
    auto writeFile = [&](const json& j) {
        std::ofstream f(root / "assets" / "prefabs" / "Door.prefab");
        f << j.dump(2);
    };
    writeFile(doorFile());
    const fs::path scenePath = root / "scenes" / "main.scene";
    const uint64_t a = 0x5000000000000001ull, b = 0x5000000000000002ull;
    {
        json s = {{"version", 1}, {"entities", json::array({entry(a), entry(b)})}};
        s["entities"][1]["prefabOverrides"] = {{"entities", {{std::to_string(kDoor), {{"set", {{"transform", tf(6)}, {"name", "Door (2)"}}}}}}}};
        std::ofstream f(scenePath);
        f << s.dump(2);
    }

    std::printf("7. save and load\n");
    {
        AssetRegistry meshes; TextureRegistry textures; MaterialRegistry materials;
        AssetStorage storage{meshes, textures, materials};
        flecs::world w;
        CHECK(SceneSerializer::loadAsync(scenePath, w, storage, SceneAssets{}, nullptr, root),
              "a scene of two door instances loads");
        int parts = 0;
        w.each([&](flecs::entity, const PrefabPart&) { ++parts; });
        CHECK(parts == 8, "as 8 entities, each marked a part (%d)", parts);
        const flecs::entity bLamp = findById(w, prefab::partId(b, kLamp));
        const flecs::entity bRoot = findById(w, b);
        CHECK(bLamp.is_alive() && bLamp.target(flecs::ChildOf) == findById(w, prefab::partId(b, kFrame)),
              "the second door's lamp, under its frame");
        CHECK(bRoot.is_alive() && bRoot.get<Transform>().position.x == 6.0f && bRoot.get<Name>().value == "Door (2)",
              "where its copy put it, named as its copy named it");
        CHECK(bRoot.has<PrefabInstance>() && bRoot.get<PrefabInstance>().path == "assets/prefabs/Door.prefab",
              "its root knows its file");
        MetaRegistry::registerAll(w);
        simhash::registerClassification(w);
        std::vector<std::string> unclassified;
        CHECK(simhash::auditCoverage(w, unclassified),
              "the determinism gate knows both marks are not simulation (%zu unclassified)", unclassified.size());
        bLamp.get_mut<Light>().intensity = 9.0f;
        CHECK(SceneSerializer::save(scenePath, w, meshes, nullptr, root), "saved");
    }
    {
        std::ifstream f(scenePath);
        const json s = json::parse(f);
        CHECK(s["entities"].size() == 2, "on disk: two entries (%zu)", s["entities"].size());
        const json* e = byId(s, b);
        CHECK(e && (*e)["prefabOverrides"]["entities"][std::to_string(kLamp)]["set"] ==
                       json({{"light", {{"intensity", 9.0}}}}),
              "the second keeps its lamp's intensity, and only that");
        const json* first = byId(s, a);
        CHECK(first && !(*first)["prefabOverrides"]["entities"].contains(std::to_string(kLamp)),
              "the first keeps nothing of the lamp's");
    }
    // The prefab edited: every copy has it, the second still its own intensity.
    {
        json edited = doorFile();
        edited["entities"][2]["light"]["range"] = 25.0;
        edited["entities"][2]["light"]["intensity"] = 2.0;
        writeFile(edited);
        AssetRegistry meshes; TextureRegistry textures; MaterialRegistry materials;
        AssetStorage storage{meshes, textures, materials};
        flecs::world w;
        SceneSerializer::loadAsync(scenePath, w, storage, SceneAssets{}, nullptr, root);
        const Light* la = findById(w, prefab::partId(a, kLamp)).try_get<Light>();
        const Light* lb = findById(w, prefab::partId(b, kLamp)).try_get<Light>();
        CHECK(la && la->range == 25.0f && la->intensity == 2.0f, "the file edited: the first door has its range and intensity");
        CHECK(lb && lb->range == 25.0f && lb->intensity == 9.0f, "the second its range, and its own intensity");
    }

    std::printf("8. cooked\n");
    {
        const fs::path cooked = root / ".cache" / "scenes" / "main.cooked";
        const cooked_scene::Packer packer = EntitySerde::scenePacker();
        CHECK(cookSceneFile(scenePath, cooked, nullptr, root, &packer), "the scene cooks");
        flecs::world world;
        MetaRegistry::registerAll(world);
        AssetRegistry meshes; TextureRegistry textures; MaterialRegistry materials;
        AssetService assets({meshes, textures, materials});
        assets.setProjectRoot(root);
        SceneService svc({assets, meshes, textures, materials, world});
        svc.setCacheRoot(root / ".cache");
        const uint32_t h = svc.loadScene("scenes/main.cooked");
        CHECK(h && svc.sceneEntityCount(h) == 8, "the game loads both doors whole, with no prefab file (%u)",
              h ? svc.sceneEntityCount(h) : 0);
        const flecs::entity bLamp = findById(world, prefab::partId(b, kLamp));
        CHECK(bLamp.is_alive() && bLamp.get<Light>().intensity == 9.0f &&
                  bLamp.target(flecs::ChildOf) == findById(world, prefab::partId(b, kFrame)),
              "the second's lamp, its own intensity, under its frame");
        const auto cookedAt = fs::last_write_time(cooked);
        CHECK(!sceneDependsOnNewerAssets(scenePath, cookedAt, nullptr, root, root / ".cache"),
              "cooked after the prefab: not stale");
        fs::last_write_time(root / "assets" / "prefabs" / "Door.prefab", cookedAt + std::chrono::seconds(5));
        CHECK(sceneDependsOnNewerAssets(scenePath, cookedAt, nullptr, root, root / ".cache"),
              "the prefab edited since: stale, so it cooks again");
    }

    std::printf("10. instances by their file's uuid (WO-144)\n");
    {
        const std::string doorUuid = "4c0ffee0-1234-4abc-8def-0123456789ab";
        std::ofstream(root / "assets" / "prefabs" / "Door.prefab.asset") << "uuid = \"" << doorUuid << "\"\n";
        {
            AssetRegistry meshes; TextureRegistry textures; MaterialRegistry materials;
            AssetStorage storage{meshes, textures, materials};
            flecs::world w;
            SceneSerializer::loadAsync(scenePath, w, storage, SceneAssets{}, nullptr, root);
            CHECK(SceneSerializer::save(scenePath, w, meshes, nullptr, root), "a scene saved before uuids, saved again");
        }
        {
            std::ifstream f(scenePath);
            const json s = json::parse(f);
            const json* e = byId(s, b);
            CHECK(e && (*e)["prefab"] == json({{"uuid", doorUuid}, {"path", "assets/prefabs/Door.prefab"}}),
                  "each instance names its file by uuid and path");
        }
        // Moved and renamed outside the editor, with its sidecar.
        fs::create_directories(root / "assets" / "props");
        fs::rename(root / "assets" / "prefabs" / "Door.prefab", root / "assets" / "props" / "FrontDoor.prefab");
        fs::rename(root / "assets" / "prefabs" / "Door.prefab.asset", root / "assets" / "props" / "FrontDoor.prefab.asset");
        {
            AssetRegistry meshes; TextureRegistry textures; MaterialRegistry materials;
            AssetStorage storage{meshes, textures, materials};
            flecs::world w;
            SceneSerializer::loadAsync(scenePath, w, storage, SceneAssets{}, nullptr, root);
            int parts = 0;
            w.each([&](flecs::entity, const PrefabPart&) { ++parts; });
            const flecs::entity bRoot = findById(w, b);
            CHECK(parts == 8 && bRoot.is_alive() && bRoot.get<PrefabInstance>().path == "assets/props/FrontDoor.prefab",
                  "the prefab moved and renamed: both doors load whole, from its new path (%d parts)", parts);
            CHECK(SceneSerializer::save(scenePath, w, meshes, nullptr, root), "saved");
        }
        {
            std::ifstream f(scenePath);
            const json s = json::parse(f);
            const json* e = byId(s, a);
            CHECK(e && (*e)["prefab"] == json({{"uuid", doorUuid}, {"path", "assets/props/FrontDoor.prefab"}}),
                  "and written back with its new path, the same uuid");
        }
        // The cook finds it too, from a scene still naming the old path.
        {
            json s;
            { std::ifstream f(scenePath); s = json::parse(f); }
            for (json& e : s["entities"]) e["prefab"]["path"] = "assets/prefabs/Door.prefab";
            { std::ofstream f(scenePath); f << s.dump(2); }
            const fs::path cooked = root / ".cache" / "scenes" / "main.cooked";
            const cooked_scene::Packer packer = EntitySerde::scenePacker();
            CHECK(cookSceneFile(scenePath, cooked, nullptr, root, &packer), "a scene naming the old path cooks");
            flecs::world world;
            MetaRegistry::registerAll(world);
            AssetRegistry meshes; TextureRegistry textures; MaterialRegistry materials;
            AssetService assets({meshes, textures, materials});
            assets.setProjectRoot(root);
            SceneService svc({assets, meshes, textures, materials, world});
            svc.setCacheRoot(root / ".cache");
            const uint32_t h = svc.loadScene("scenes/main.cooked");
            CHECK(h && svc.sceneEntityCount(h) == 8, "and the game loads both doors whole (%u)", h ? svc.sceneEntityCount(h) : 0);
        }
        // A uuid no prefab has: read by its path, as before uuids.
        {
            json s = {{"entities", json::array({{{"id", 77}, {"prefab", {{"uuid", "0badc0de-0000-4000-8000-000000000000"},
                                                                       {"path", "assets/props/FrontDoor.prefab"}}}}})}};
            CHECK(prefab::resolveFiles(s, root) == 0 && s["entities"][0]["prefab"]["path"] == "assets/props/FrontDoor.prefab",
                  "a uuid no prefab has keeps its path");
        }
    }

    std::printf("9. a file that is not a tree, parents first\n");
    {
        auto bad = [](std::vector<std::pair<uint64_t, uint64_t>> idParent) {
            json list = json::array();
            for (auto [id, parent] : idParent) {
                json e = {{"id", id}, {"name", "E"}};
                if (parent) e["parentId"] = parent;
                list.push_back(e);
            }
            return json{{"prefab", 1}, {"entities", list}};
        };
        const struct { const char* what; json file; } cases[] = {
            {"an entity under itself", bad({{1, 0}, {2, 1}, {3, 3}})},
            {"two entities under each other", bad({{1, 0}, {2, 3}, {3, 2}})},
            {"a child before its parent", bad({{1, 0}, {3, 2}, {2, 1}})},
        };
        for (const auto& c : cases) {
            std::string why;
            CHECK(!prefab::entitiesOf(c.file, &why), "%s: refused", c.what);
            json f = c.file;
            prefab::Loader one = [&](const std::string&) -> const json* { return &f; };
            // The deleted parent is listed after its child: read in one pass,
            // the child would stay with no parent in the instance.
            json e = entry(inst, {{"removed", json::array({2})}});
            json s = {{"entities", json::array({e})}};
            prefab::expand(s, one);
            CHECK(s["entities"].size() == 1 && s["entities"][0] == e, "%s: the instance kept as saved", c.what);
        }
    }

    fs::remove_all(root);
    if (g_failures) {
        std::printf("\nprefab_test: %d FAILURE(S)\n", g_failures);
        return 1;
    }
    std::printf("\nprefab_test: all passed\n");
    return 0;
}
