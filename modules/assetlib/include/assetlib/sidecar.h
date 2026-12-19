#pragma once
// ── An asset's sidecar: its committed identity (WO-144, DR-0049) ────────────
// `barrel.glb` has `barrel.glb.asset` beside it, committed and moved with it:
//     # The asset's identity (engine, WO-144): commit it with the asset and move them together.
//     uuid = "3f2c1a0e-...."
// Header-only and free of the database, so code that only needs to know which
// asset a file is (a scene's prefab instances, src/assets/prefab.h) reads it
// without the registry. AssetRegistry::scan writes them.
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <string>

namespace assetlib {

inline constexpr const char* kSidecarSuffix = ".asset";

inline std::filesystem::path sidecarOf(const std::filesystem::path& asset) {
    std::filesystem::path s = asset;
    s += kSidecarSuffix;
    return s;
}

enum class SidecarRead { None, Ok, Malformed };

// The uuid a sidecar holds, as text in its canonical form (8-4-4-4-12, lower-
// case hex). None: no sidecar; Malformed: one with no such line.
inline SidecarRead readSidecarText(const std::filesystem::path& asset, std::string& uuid) {
    std::FILE* f = std::fopen(sidecarOf(asset).string().c_str(), "rb");
    if (!f) return SidecarRead::None;
    char buf[512];
    const size_t n = std::fread(buf, 1, sizeof buf - 1, f);
    std::fclose(f);
    buf[n] = 0;
    for (const char* line = buf; *line;) {
        const char* end = std::strchr(line, '\n');
        const std::string l(line, end ? size_t(end - line) : std::strlen(line));
        line = end ? end + 1 : line + l.size();
        const size_t a = l.find_first_not_of(" \t");
        if (a == std::string::npos || l[a] == '#' || l.compare(a, 4, "uuid") != 0) continue;
        const size_t q1 = l.find('"', a), q2 = q1 == std::string::npos ? q1 : l.find('"', q1 + 1);
        if (q2 == std::string::npos || q2 - q1 - 1 != 36) return SidecarRead::Malformed;
        uuid = l.substr(q1 + 1, 36);
        for (size_t i = 0; i < 36; ++i) {
            const char c = uuid[i];
            const bool dash = i == 8 || i == 13 || i == 18 || i == 23;
            if (dash ? c != '-' : !((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'))) return SidecarRead::Malformed;
        }
        return uuid == "00000000-0000-0000-0000-000000000000" ? SidecarRead::Malformed : SidecarRead::Ok;
    }
    return SidecarRead::Malformed;
}

}  // namespace assetlib
