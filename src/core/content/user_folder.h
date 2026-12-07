#pragma once
// ── The game's own folder for what it writes (WO-128) ───────────────────────
// Saves, settings, logs and caches. Never inside the package: a signed macOS
// app is sealed (macos.bundle-read-only) and an installed game's folder is
// often not writable. Where it is, per platform, is the profiles' "userDir"
// (src/tools/packaging/platforms/), said once here for the runtime:
//
//   macOS    ~/Library/Application Support/<appId>
//   Windows  %LOCALAPPDATA%\<company>\<name>   (<name> alone with no company)
//   Linux    ${XDG_DATA_HOME:-~/.local/share}/<appId>
//
// A game in development (content loose, not packed) writes to
// <project>/.cache/user instead, so a test run never touches a player's saves
// and a fresh checkout starts clean.

#include <filesystem>
#include <string>

namespace content {

struct GameIdentity {
    std::string appId, company, name;   // project.json "build" (engine_build writes it resolved)
};

// The folder, not created. Empty when the OS gives no home to put it under.
std::filesystem::path userFolder(const std::filesystem::path& projectRoot, bool shipped, const GameIdentity& id);

// The identity from a project.json's text: "build".appId/company/name, else
// the project's "name". Unreadable text gives the defaults.
GameIdentity gameIdentity(const std::string& projectJsonText);

}  // namespace content
