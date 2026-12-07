#include "core/content/user_folder.h"

#include <cstdlib>

#include <nlohmann/json.hpp>

namespace fs = std::filesystem;

namespace content {

namespace {
std::string env(const char* name) {
    const char* v = std::getenv(name);
    return v ? v : "";
}
// One path segment: no separators, no "..", nothing a file system refuses.
std::string segment(std::string s) {
    for (char& c : s)
        if (c == '/' || c == '\\' || c == ':' || c == '*' || c == '?' || c == '"' || c == '<' || c == '>' || c == '|' ||
            (unsigned char)c < 0x20)
            c = '_';
    while (!s.empty() && (s.back() == '.' || s.back() == ' ')) s.pop_back();
    if (s.empty() || s == "." || s == "..") s = "Game";
    return s;
}
}  // namespace

fs::path userFolder(const fs::path& projectRoot, bool shipped, const GameIdentity& id) {
    if (!shipped) return projectRoot / ".cache" / "user";
    const std::string appId = segment(id.appId.empty() ? id.name : id.appId);
#if defined(_WIN32)
    const std::string base = env("LOCALAPPDATA");
    if (base.empty()) return {};
    // The environment is the system code page; the names are UTF-8.
    auto utf8 = [](const std::string& s) { return fs::path(std::u8string(s.begin(), s.end())); };
    fs::path p = fs::path(base);
    if (!id.company.empty()) p /= utf8(segment(id.company));
    return p / utf8(segment(id.name.empty() ? appId : id.name));
#elif defined(__APPLE__)
    const std::string home = env("HOME");
    if (home.empty()) return {};
    return fs::path(home) / "Library" / "Application Support" / appId;
#elif defined(__ANDROID__)
#error "port: Android's user folder is the app's files dir (Context.getFilesDir), not XDG"
#elif defined(__linux__)
    std::string base = env("XDG_DATA_HOME");
    // The spec: a relative XDG_DATA_HOME is invalid and is ignored.
    if (base.empty() || base[0] != '/') {
        const std::string home = env("HOME");
        if (home.empty()) return {};
        base = home + "/.local/share";
    }
    return fs::path(base) / appId;
#else
#error "port: where this OS keeps a user's app data"
#endif
}

GameIdentity gameIdentity(const std::string& text) {
    GameIdentity id;
    try {
        const nlohmann::json j = nlohmann::json::parse(text);
        if (!j.is_object()) return id;
        id.name = j.value("name", std::string());
        if (auto b = j.find("build"); b != j.end() && b->is_object()) {
            id.appId = b->value("appId", std::string());
            id.company = b->value("company", std::string());
            if (const std::string n = b->value("name", std::string()); !n.empty()) id.name = n;
        }
    } catch (...) {
    }
    return id;
}

}  // namespace content
