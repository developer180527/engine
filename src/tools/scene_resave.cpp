// scene_resave — load a project's scene, wait for async imports, save it back.
//
//   scene_resave [project-dir] [input.scene] [output.scene]
//   (input defaults to the project's lastScene)
//
// Two jobs:
//   1. Migration: re-saving upgrades legacy scenes (absolute sourcePath,
//      session-handle skeletonId/clipId) to the AssetRef format
//      (uuid + project-relative path, semantic clipIndex).
//   2. Round-trip test harness for the serializer — output defaults to
//      /tmp/<scene>.resaved so nothing is overwritten unless asked.
#include <engine/engine.h>
#include "scene/scene_serializer.h"
#include "runtime/services/async_loader.h"
#include "runtime/services/scene_assets_host.h"
#include "runtime/platform/headless_platform.h"

#include "cli_args.h"
#include "core/json_read.h"

#include <cstdio>
#include <fstream>
#include <memory>
#include <set>
#include <string>

// What a resave drops, said (WO-107): an entity that is not saved, a parent
// that is not in the scene, a transform field that is not numbers, an
// "entities" that is not a list. The serializer loads each of these as best
// it can, without a word; a migration should not lose data unannounced.
// Returns how many were said.
static int reportLosses(const std::filesystem::path& in, const std::filesystem::path& out) {
    nlohmann::json src, dst;
    try {
        std::ifstream f(in, std::ios::binary);
        src = jsonread::parseBounded(f);
        std::ifstream g(out, std::ios::binary);
        dst = jsonread::parseBounded(g);
    } catch (const std::exception&) {
        return 0;   // the load or the save said so already
    }
    int said = 0;
    auto warn = [&](const std::string& what) {
        std::fprintf(stderr, "scene_resave: warning: %s: %s\n", in.filename().string().c_str(), what.c_str());
        ++said;
    };
    if (!src.is_object()) return 0;
    const auto ents = src.find("entities");
    if (ents == src.end()) return 0;
    if (!ents->is_array()) {
        warn("\"entities\" is not a list: the scene is saved with none");
        return said;
    }
    std::set<uint64_t> ids, saved;
    for (const auto& je : *ents)
        if (je.is_object()) if (const uint64_t id = jsonread::readU64(je, "id", 0)) ids.insert(id);
    if (const auto d = dst.is_object() ? dst.find("entities") : dst.end(); d != dst.end() && d->is_array())
        for (const auto& je : *d)
            if (je.is_object()) if (const uint64_t id = jsonread::readU64(je, "id", 0)) saved.insert(id);

    for (size_t i = 0; i < ents->size(); ++i) {
        const auto& je = (*ents)[i];
        const std::string at = "entities[" + std::to_string(i) + "]";
        if (!je.is_object()) { warn(at + " is not an object: dropped"); continue; }
        const std::string name = jsonread::readString(je, "name", "");
        const std::string who = at + (name.empty() ? "" : " '" + name + "'");
        if (const auto p = je.find("parentId"); p != je.end()) {
            const uint64_t pid = jsonread::readU64(je, "parentId", 0);
            if (!p->is_number_unsigned() && !p->is_number_integer())
                warn(who + ": \"parentId\" is not a number: saved without a parent");
            else if (pid && !ids.count(pid))
                warn(who + ": \"parentId\" " + std::to_string(pid) +
                     " is no entity in the scene: saved without a parent");
        }
        if (const auto t = je.find("transform"); t != je.end()) {
            if (!t->is_object()) warn(who + ": \"transform\" is not an object: saved as the default");
            else
                for (const char* k : {"position", "rotation", "scale"}) {
                    const auto v = t->find(k);
                    if (v == t->end()) continue;
                    bool numbers = v->is_array();
                    if (numbers) for (const auto& x : *v) numbers = numbers && x.is_number();
                    if (!numbers)
                        warn(who + ": \"transform." + k + "\" is not a list of numbers: saved as the default");
                }
        }
        const uint64_t id = jsonread::readU64(je, "id", 0);
        if (id && !saved.empty() && !saved.count(id)) {
            bool components = false;
            for (auto it = je.begin(); it != je.end(); ++it)
                if (it.key() != "id" && it.key() != "name" && it.key() != "parentId") components = true;
            warn(who + " is not in the saved scene" + (components ? "" : " (it has no components)"));
        }
    }
    if (saved.empty() && !ids.empty())
        warn(std::to_string(ids.size()) + " entities in, none in the saved scene");
    return said;
}

static int toolMain(int argc, char** argv) {
    if (const int rc = cliCheckPositionalOnly(argc, argv, "scene_resave",
            "usage: scene_resave [project-dir] [input.scene] [output.scene]\n"
            "\n"
            "Loads a scene, waits for its imports, and saves it back: migrates a\n"
            "legacy scene, or round-trips the serializer. input defaults to the\n"
            "project's lastScene; output to /tmp/<scene>.resaved.\n",
            3); rc >= 0)
        return rc;
    EngineConfig cfg;
    if (argc > 1) cfg.projectRoot = argv[1];

    // Headless: a tool that reads and writes files needs no window, and on a
    // machine with no display the windowed platform could not start (CI's
    // Linux legs), which ended the run here without a word.
    EngineRuntime engine;
    if (!engine.init(cfg, std::make_unique<HeadlessPlatform>())) {
        std::fprintf(stderr, "scene_resave: the engine did not start\n");
        return 1;
    }
    if (!engine.hasProject()) {
        std::fprintf(stderr, "scene_resave: no project found\n");
        return 2;
    }

    auto& ctx = engine.ctx();
    AssetStorage storage{ctx.assets, ctx.textures, ctx.materials,
                         ctx.skeletons, ctx.clips};

    AsyncLoader loader;
    loader.setRegistry(&engine.assetLib());
    loader.setProjectRoot(engine.project().projectRoot);

    std::filesystem::path scenePath = (argc > 2)
        ? std::filesystem::path(argv[2])
        : engine.project().projectRoot / engine.project().lastScene;
    {   // A path that cannot be read is said so here, not as an exception
        // from inside the loader (a symlink loop, a name too long).
        std::error_code ec;
        if (!std::filesystem::is_regular_file(scenePath, ec)) {
            std::fprintf(stderr, "scene_resave: cannot read %s%s%s\n", scenePath.string().c_str(),
                         ec ? ": " : "", ec ? ec.message().c_str() : "");
            engine.shutdown();
            return 1;
        }
    }
    const SceneAssets sceneAssets = sceneAssetsFor(ctx.assetService, &loader);
    if (!SceneSerializer::loadAsync(scenePath, ctx.ecs, storage, sceneAssets,
                                    ctx.primitives,
                                    engine.project().projectRoot,
                                    &engine.assetLib()))
        return 1;

    // Pump frames until all async imports drain (cap ~20s just in case).
    float dt = 0.0f;
    int idleFrames = 0;
    for (int i = 0; i < 1200 && idleFrames < 30; ++i) {
        if (!engine.frameBegin(dt)) break;
        bool drained = loader.drainOne(storage);
        idleFrames = (drained || loader.pendingCount() > 0) ? 0 : idleFrames + 1;
        engine.frameEnd();
    }

    std::filesystem::path out = (argc > 3)
        ? std::filesystem::path(argv[3])
        : std::filesystem::path("/tmp") / (scenePath.stem().string() + ".resaved");
    bool ok = SceneSerializer::save(out, ctx.ecs, ctx.assets,
                                    &engine.assetLib(),
                                    engine.project().projectRoot, &sceneAssets);
    const int lost = ok ? reportLosses(scenePath, out) : 0;
    std::printf("scene_resave: %s -> %s (%s%s)\n",
                scenePath.string().c_str(), out.string().c_str(),
                ok ? "ok" : "FAILED",
                lost ? (", " + std::to_string(lost) + " warning(s) of what was dropped").c_str() : "");
    engine.shutdown();
    return ok ? 0 : 1;
}

int main(int argc, char** argv) {
    return cliGuardedMain("scene_resave", 1, [&] { return toolMain(argc, argv); });
}
