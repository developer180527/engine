// scene_resave_test — a resave changes nothing (WO-142).
//
// Every scene committed in the repository's sample projects, opened as the
// editor opens it (a copy of the project, no .cache, its kits' declared
// components registered) and saved with no edit, must come back as the same
// bytes; and every project.json, saved with no edit, untouched. Each
// difference is reported by line, so the failure says what moved.
// First the two rules that make a file canonical: a float saved as the
// shortest decimal that reads back to the same bits, and entities sorted by
// id with each after its parent.
//
//   scene_resave_test [--keep]   --keep leaves the copies to diff by hand
#include "editor/core/session.h"
#include "runtime/platform/headless_platform.h"
#include "scene/scene_serializer.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

namespace fs = std::filesystem;

static int g_failures = 0;

static std::string readFile(const fs::path& p) {
    std::ifstream f(p, std::ios::binary);
    std::stringstream ss;
    ss << f.rdbuf();
    return ss.str();
}
static std::vector<std::string> lines(const std::string& s) {
    std::vector<std::string> out;
    std::istringstream in(s);
    for (std::string l; std::getline(in, l);) out.push_back(l);
    return out;
}

// The project copied to `to`, with its kits' modules pointed at the build's
// (absolute: the copy is elsewhere) so their declared components register.
static bool copyProject(const fs::path& from, const fs::path& to) {
    fs::remove_all(to);
    std::error_code ec;
    fs::copy(from, to, fs::copy_options::recursive, ec);
    if (ec) return false;
    fs::remove_all(to / ".cache");
    std::ifstream pf(to / "project.json");
    nlohmann::json pj = nlohmann::json::parse(pf, nullptr, false);
    pf.close();
    if (pj.is_discarded()) return false;
    if (pj.contains("kits"))
        for (auto& k : pj["kits"]) {
            const fs::path m = k.value("module", std::string());
            if (!m.empty() && m.is_relative()) k["module"] = (from / m).lexically_normal().string();
        }
    std::ofstream(to / "project.json") << pj.dump(2) << "\n";
    return true;
}

static void resave(const fs::path& project, const std::string& sceneRel, bool keep) {
    const fs::path copy = fs::temp_directory_path() / ("engine_resave_" + project.filename().string());
    if (!copyProject(project, copy)) { std::printf("  FAIL  %s: could not copy\n", project.string().c_str()); ++g_failures; return; }
    {
        EngineRuntime rt;
        EngineConfig cfg;
        cfg.projectRoot = copy;
        cfg.defaultScene = false;
        cfg.openAssetDatabase = false;
        if (!rt.init(cfg, std::make_unique<HeadlessPlatform>()) || !rt.hasProject()) {
            std::printf("  FAIL  %s: does not open\n", project.string().c_str());
            ++g_failures;
            return;
        }
        engInternalHostCModules(&rt);
        EditorSession s(rt, nullptr);
        s.setProjectRoot(rt.project().projectRoot);
        s.init();
        s.setProject(rt.project());
        std::string err;
        if (!s.openScene(sceneRel, err)) {
            std::printf("  FAIL  %s: does not open: %s\n", sceneRel.c_str(), err.c_str());
            ++g_failures;
            rt.shutdown();
            return;
        }
        s.saveScene();
        rt.shutdown();
    }
    const std::string before = readFile(project / sceneRel), after = readFile(copy / sceneRel);
    if (before == after) {
        std::printf("  ok    %s/%s: a resave is the same bytes\n", project.filename().string().c_str(), sceneRel.c_str());
    } else {
        ++g_failures;
        const auto a = lines(before), b = lines(after);
        int shown = 0, differ = 0;
        for (size_t i = 0; i < std::max(a.size(), b.size()); ++i) {
            const std::string x = i < a.size() ? a[i] : "<none>", y = i < b.size() ? b[i] : "<none>";
            if (x == y) continue;
            ++differ;
            if (shown++ < 12) std::printf("        line %zu\n          was %s\n          now %s\n", i + 1, x.c_str(), y.c_str());
        }
        std::printf("  FAIL  %s/%s: a resave changed %d of %zu lines (%zu -> %zu bytes)%s\n",
                    project.filename().string().c_str(), sceneRel.c_str(), differ, a.size(), before.size(), after.size(),
                    keep ? (" -- kept at " + copy.string()).c_str() : "");
    }
    if (!keep) fs::remove_all(copy);
}

static void rules() {
    // Floats: every one of a spread of bit patterns, and the usual suspects.
    uint32_t seed = 0x9E3779B9u, wrong = 0;
    for (int i = 0; i < 200000; ++i) {
        seed ^= seed << 13; seed ^= seed >> 17; seed ^= seed << 5;
        float f;
        std::memcpy(&f, &seed, 4);
        if (!std::isfinite(f)) continue;
        const double d = jsonread::savedFloat(f);
        const float back = nlohmann::json::parse(nlohmann::json(d).dump()).get<float>();
        if (std::memcmp(&back, &f, 4) != 0) ++wrong;
    }
    if (wrong) { std::printf("  FAIL  savedFloat: %u of 200000 floats did not read back as the same bits\n", wrong); ++g_failures; }
    else std::printf("  ok    savedFloat: 200000 floats read back as the same bits\n");
    const bool shortForm = nlohmann::json(jsonread::savedFloat(0.12f)).dump() == "0.12" &&
                           nlohmann::json(jsonread::savedFloat(-1.5f)).dump() == "-1.5" &&
                           nlohmann::json(jsonread::savedFloat(1e-7f)).dump() == "1e-07";
    if (!shortForm) { std::printf("  FAIL  savedFloat: 0.12f is not saved as 0.12\n"); ++g_failures; }
    else std::printf("  ok    savedFloat: 0.12f is 0.12, not 0.11999999731779099\n");

    // Order: a child whose id is smaller than its parent's still comes after it.
    nlohmann::json es = nlohmann::json::parse(R"([{"id": 50}, {"id": 7, "parentId": 90}, {"id": 90}, {"id": 3}, {"id": 60, "parentId": 7}])");
    SceneSerializer::canonicalOrder(es);
    std::string got;
    for (const auto& e : es) got += std::to_string(e["id"].get<uint64_t>()) + " ";
    if (got != "3 50 90 7 60 ") { std::printf("  FAIL  canonicalOrder: %s\n", got.c_str()); ++g_failures; }
    else std::printf("  ok    canonicalOrder: by id, each after its parent (3 50 90 7 60)\n");
}

// project.json: loaded and saved with no edit, untouched; one edit rewrites
// its own key alone, in place, and the rest keep their text (hand-formatted
// lines too); saved again, nothing more changes.
static void projectFile(const fs::path& project) {
    const fs::path copy = fs::temp_directory_path() / ("engine_resave_pj_" + project.filename().string());
    fs::remove_all(copy);
    fs::create_directories(copy);
    fs::copy_file(project / "project.json", copy / "project.json");
    if (fs::exists(project / "assets")) fs::create_directories(copy / "assets");
    const std::string name = project.filename().string() + "/project.json";
    const std::string before = readFile(copy / "project.json");
    ProjectContext pc = ProjectContext::load(copy);
    const bool saved = pc.save();
    const std::string after = readFile(copy / "project.json");
    if (saved && after == before) std::printf("  ok    %s: a save with no edit leaves it as it was\n", name.c_str());
    else { std::printf("  FAIL  %s: a save with no edit changed it\n", name.c_str()); ++g_failures; }

    // The first edit writes the file in the saved form (two-space JSON, the
    // file's own key order); a hand-formatted file is reformatted once, as a
    // scene's first save in layout 2 is. Its values and order are kept.
    const nlohmann::ordered_json firstJson = nlohmann::ordered_json::parse(before);
    pc.graphics.shadowResolution = pc.graphics.shadowResolution == 1024 ? 2048 : 1024;
    pc.save();
    nlohmann::ordered_json once = nlohmann::ordered_json::parse(readFile(copy / "project.json"));
    std::vector<std::string> keysA, keysB;
    // A key the file did not have (the edited one) goes at the end.
    for (auto it = firstJson.begin(); it != firstJson.end(); ++it) if (it.key() != "graphics") keysA.push_back(it.key());
    for (auto it = once.begin(); it != once.end(); ++it) if (it.key() != "graphics") keysB.push_back(it.key());
    bool othersKept = keysA == keysB;
    for (auto it = firstJson.begin(); it != firstJson.end(); ++it)
        if (it.key() != "graphics" && once[it.key()] != it.value()) othersKept = false;
    if (othersKept) std::printf("  ok    %s: an edit keeps every other key's value, and the keys' order\n", name.c_str());
    else { std::printf("  FAIL  %s: an edit of graphics changed another key or the order\n", name.c_str()); ++g_failures; }
    // From then on an edit changes its own lines and no other.
    const std::string saved1 = readFile(copy / "project.json");
    ProjectContext pc2 = ProjectContext::load(copy);
    pc2.scripting.timeLimitSeconds = pc2.scripting.timeLimitSeconds + 1.0;
    pc2.save();
    const std::string edited = readFile(copy / "project.json");
    const auto x = lines(saved1), y = lines(edited);
    // A line may gain the comma JSON wants before a key appended after it.
    auto bare = [](std::string l) { while (!l.empty() && (l.back() == ',' || l.back() == ' ')) l.pop_back(); return l; };
    std::vector<std::string> yb;
    for (const auto& l : y) yb.push_back(bare(l));
    size_t other = 0;
    for (const auto& l : x) if (l.find("timeLimitSeconds") == std::string::npos && l.find("scripting") == std::string::npos &&
                                std::find(yb.begin(), yb.end(), bare(l)) == yb.end()) ++other;
    if (other == 0) std::printf("  ok    %s: then an edit rewrites only its own key's lines\n", name.c_str());
    else { std::printf("  FAIL  %s: an edit of scripting changed %zu other line(s)\n", name.c_str(), other); ++g_failures; }
    ProjectContext::load(copy).save();
    if (readFile(copy / "project.json") == edited) std::printf("  ok    %s: saved again, nothing more changes\n", name.c_str());
    else { std::printf("  FAIL  %s: a second save changed it again\n", name.c_str()); ++g_failures; }
    fs::remove_all(copy);
}

int main(int argc, char** argv) {
    const bool keep = argc > 1 && std::strcmp(argv[1], "--keep") == 0;
    rules();
    const fs::path repo = ENGINE_SOURCE_DIR;
    int scenes = 0;
    for (const auto& pj : fs::recursive_directory_iterator(repo / "samples")) {
        if (pj.path().filename() != "project.json") continue;
        const fs::path project = pj.path().parent_path();
        projectFile(project);
        for (const auto& e : fs::recursive_directory_iterator(project)) {
            const fs::path rel = e.path().lexically_relative(project);
            if (*rel.begin() == ".cache" || e.path().extension() != ".scene") continue;
            resave(project, rel.generic_string(), keep);
            ++scenes;
        }
    }
    if (g_failures) std::printf("\nFAILED: %d of %d scene(s)\n", g_failures, scenes);
    else std::printf("\nall passed (%d scene(s))\n", scenes);
    return g_failures ? 1 : 0;
}
