#pragma once

#include <string>
#include <filesystem>

#include "core/os/os_system.h"

// Resolves asset paths relative to the engine executable, NOT the current
// working directory.
//
// Why: when you run `./build/engine` from the repo root, CWD is the repo
// root. When you run it from `build/` directly, CWD is `build/`. When the
// engine is eventually packaged and shipped, CWD is wherever the user
// double-clicked from. None of those are reliable.
//
// The executable's location IS reliable — it's wherever the binary was
// installed/built to. Assets shipped alongside the binary are findable
// from there.
//
// Resolution order:
//   1. <exe_dir>/assets/<path>     (when binary lives next to assets/)
//   2. <exe_dir>/../assets/<path>  (during dev: build/engine + repo/assets)

namespace asset_path {

// Cached at first call.
//
// Runs inside a static initializer, so it must NEVER let an exception escape:
// an uncaught throw here (e.g. fs::canonical failing under a chroot/flatpak
// where /proc is masked, or a path that won't resolve) calls std::terminate
// before main() even begins. Every filesystem call uses the error_code
// overloads, and os::executablePath never throws, so any surprise degrades to
// the current-working-directory fallback instead of killing the process.
inline const std::filesystem::path& executableDir() {
    static const std::filesystem::path dir = []() -> std::filesystem::path {
        namespace fs = std::filesystem;
        std::error_code ec;
        const fs::path exe = engine::os::executablePath();   // never throws
        if (!exe.empty()) return exe.parent_path();
        auto cwd = fs::current_path(ec);
        return ec ? fs::path{} : cwd;                   // last-resort fallback
    }();
    return dir;
}

// Resolve a path like "Duck.gltf" or "models/character.glb" to a full path.
// Tries <exe_dir>/assets/<rel>, then <exe_dir>/../assets/<rel>.
inline std::string resolve(const std::string& relativeToAssets) {
    namespace fs = std::filesystem;

    const fs::path exeDir = executableDir();

    const fs::path candidate1 = exeDir / "assets" / relativeToAssets;
    if (fs::exists(candidate1)) {
        return candidate1.string();
    }

    const fs::path candidate2 = exeDir / ".." / "assets" / relativeToAssets;
    if (fs::exists(candidate2)) {
        return fs::weakly_canonical(candidate2).string();
    }

    // Return the first candidate even though it doesn't exist — caller
    // reports a clean "not found" error referencing this path.
    return candidate1.string();
}

} // namespace asset_path
