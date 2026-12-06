#pragma once
// ── An asset dragged from the Assets panel (WO-105) ─────────────────────────
// libgui's drag carries a uint64 (libgui_drag_source), and a file is a path:
// the Assets panel gives each row the id of its path and keeps the path, and
// whoever takes the drop asks for it back. The ImGui editor's equivalent is
// the "ASSET_PATH" payload, which carries the path itself.
#include <libgui.h>

#include <cstdint>
#include <string>
#include <unordered_map>

namespace edlg {

inline constexpr const char* kAssetDrag = "asset";

class AssetPaths {
public:
    // The value to drag for `path`: the same every frame.
    uint64_t add(const std::string& path) {
        const uint64_t v = libgui_id_from_name(path.c_str());
        m_paths.emplace(v, path);
        return v;
    }
    // The path a dropped value stands for, or nullptr.
    const std::string* find(uint64_t v) const {
        const auto it = m_paths.find(v);
        return it == m_paths.end() ? nullptr : &it->second;
    }

private:
    std::unordered_map<uint64_t, std::string> m_paths;
};

}  // namespace edlg
