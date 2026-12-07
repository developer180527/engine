// ── eng_user_data_dir_test — engGetUserDataDir, the game's folder (WO-128) ──
//
//   1. An engine made without a project: ENG_ERROR_NOT_FOUND.
//   2. A project in development (no packs): <project>/.cache/user, created.
//      The length alone with a NULL buffer; a short buffer is cut and
//      NUL-terminated; out_length NULL and a buffer-less capacity are refused.
//   3. The same project shipped (a pack in packs/): the per-user folder under
//      HOME, named by project.json's "build".appId, created; never inside the
//      project.
#include <eng/engine.h>

#include "tools/packaging/pack_writer.h"

#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>

namespace fs = std::filesystem;
namespace { int g_failures = 0; }
#define CHECK(c, ...) do { if (!(c)) { std::printf("  FAIL  " __VA_ARGS__); std::printf("  (%s:%d)\n", __FILE__, __LINE__); ++g_failures; } \
                           else { std::printf("  ok    " __VA_ARGS__); std::printf("\n"); } } while (0)

static void writeFile(const fs::path& p, const std::string& s) {
    fs::create_directories(p.parent_path());
    std::ofstream(p, std::ios::binary) << s;
}

static EngEngine* make(const fs::path& project) {
    EngEngineDesc d = ENG_INIT(EngEngineDesc);
    d.api_version = ENG_API_VERSION;
    d.app_name = "eng_user_data_dir_test";
    const std::string p = project.string();
    if (!project.empty()) d.project_path = p.c_str();
    EngEngine* e = nullptr;
    const EngResult r = engCreateEngine(&d, &e);
    if (r != ENG_OK) std::printf("  (engCreateEngine: %d)\n", r);
    return e;
}

static std::string dirOf(EngEngine* e, EngResult* res = nullptr) {
    uint32_t n = 0;
    EngResult r = engGetUserDataDir(e, nullptr, 0, &n);
    std::string s;
    if (r == ENG_OK) {
        s.resize(n + 1);
        r = engGetUserDataDir(e, s.data(), n + 1, &n);
        s.resize(n);
    }
    if (res) *res = r;
    return s;
}

static void setEnv(const char* k, const std::string& v) {
#if defined(_WIN32)
    _putenv_s(k, v.c_str());
#else
    if (v.empty()) unsetenv(k); else setenv(k, v.c_str(), 1);
#endif
}

int main() {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    std::printf("eng_user_data_dir_test\n");

    const fs::path tmp = fs::temp_directory_path() / "engine_eng_user_data_dir_test";
    fs::remove_all(tmp);
    const fs::path project = tmp / "Game";
    writeFile(project / "project.json",
              R"({"name": "Game", "lastScene": "scenes/main.scene",)"
              R"( "build": {"appId": "com.example.udtest", "name": "UD Test"}})");
    writeFile(project / ".cache" / "scenes" / "main.cooked", "not read here");

    {   // 1
        EngEngine* e = make({});
        EngResult r = ENG_OK;
        const std::string s = dirOf(e, &r);
        CHECK(r == ENG_ERROR_NOT_FOUND && s.empty(), "an engine with no project: not found (%d)", r);
        engDestroyEngine(e);
    }
    {   // 2
        EngEngine* e = make(project);
        CHECK(e != nullptr, "an engine on a project in development");
        EngResult r = ENG_OK;
        const std::string s = dirOf(e, &r);
        const fs::path want = (project / ".cache" / "user").lexically_normal();
        CHECK(r == ENG_OK && fs::path(s) == want, "its folder is <project>/.cache/user (%s)", s.c_str());
        CHECK(fs::is_directory(want), "and it exists");

        uint32_t n = 0;
        char small[8];
        r = engGetUserDataDir(e, small, sizeof small, &n);
        CHECK(r == ENG_OK && n == s.size() && std::string(small) == s.substr(0, 7),
              "a short buffer is cut and NUL-terminated; the length is the whole path's (%u)", n);
        CHECK(engGetUserDataDir(e, nullptr, 0, nullptr) == ENG_ERROR_INVALID_ARGUMENT, "out_length NULL is refused");
        CHECK(engGetUserDataDir(e, nullptr, 4, &n) == ENG_ERROR_INVALID_ARGUMENT, "a capacity with no buffer is refused");
        engDestroyEngine(e);
    }
    {   // 3
        std::string why;
        const bool packed = pkg::writePack(project / "packs" / "shared.epak",
                                           {{".cache/scenes/main.cooked", project / ".cache" / "scenes" / "main.cooked"}},
                                           nullptr, why);
        CHECK(packed, "the project shipped: its scene in a pack %s", why.c_str());
        fs::remove(project / ".cache" / "scenes" / "main.cooked");
        fs::remove_all(project / ".cache" / "user");   // made by 2
        const fs::path home = tmp / "home";
        fs::create_directories(home);
#if defined(_WIN32)
        const char* var = "LOCALAPPDATA";
        const fs::path want = home / "UD Test";
#elif defined(__APPLE__)
        const char* var = "HOME";
        const fs::path want = home / "Library" / "Application Support" / "com.example.udtest";
#else
        const char* var = "HOME";
        setEnv("XDG_DATA_HOME", "");
        const fs::path want = home / ".local" / "share" / "com.example.udtest";
#endif
        const char* old = std::getenv(var);
        const std::string saved = old ? old : "";
        setEnv(var, home.string());
        EngEngine* e = make(project);
        CHECK(e != nullptr, "an engine on the shipped project");
        EngResult r = ENG_OK;
        const std::string s = dirOf(e, &r);
        CHECK(r == ENG_OK && fs::path(s) == want.lexically_normal(), "its folder is the per-user one (%s)", s.c_str());
        CHECK(fs::is_directory(want), "and it exists");
        CHECK(!fs::exists(project / ".cache" / "user"), "nothing new inside the project");
        engDestroyEngine(e);
        setEnv(var, saved);
    }

    fs::remove_all(tmp);
    std::printf("%s (%d failure%s)\n", g_failures ? "FAILED" : "PASSED", g_failures, g_failures == 1 ? "" : "s");
    return g_failures ? 1 : 0;
}
