// script_paths — which files a script may make the engine open (WO-108).
//
// A script names files by path: its own module, and what it loads through
// Assets, Scene and Audio. Each is opened only if it is inside the project and
// is an ordinary file, never a device, a pipe or a folder:
//   - the name is relative, with no `..` part, no `:` (a drive, a URL, an NTFS
//     stream), no NUL, and no part Windows reads as a device (CON, NUL, COM1,
//     LPT1 and the rest, with any extension);
//   - where the file exists, the file itself, links followed, is inside the
//     project and is a regular file. A link inside the project to /dev/zero, to
//     a pipe or to a file elsewhere is refused;
//   - a name that does not exist yet passes if the folder it would be in is
//     inside the project: the load fails on its own, with its own message.
// With no project (a code-first program, a test) a script opens nothing.
//
// The name was checked as text alone: a link, a pipe made with mkfifo, or a
// file named NUL went through, and a pipe blocked the game for ever.
#pragma once

#include <assetlib/file_names.h>

#include <algorithm>
#include <cctype>
#include <filesystem>
#include <string>
#include <string_view>
#include <system_error>

namespace script_paths {

// Windows opens a device for these names in any folder, with any extension.
// One copy, in assetlib, shared with the DDC manifest (WO-117).
using assetlib::isWindowsDeviceName;

inline bool inside(const std::filesystem::path& root, const std::filesystem::path& p) {
    const std::filesystem::path rel = p.lexically_relative(root);
    return !rel.empty() && *rel.begin() != ".." && !rel.is_absolute();
}

// The project folder as refuse() needs it: links resolved. Worked out once, when
// the project is set, not on every call: a script asking for a file a million
// times paid a realpath of the project folder each time (CI 48999601099).
// Empty if there is no project or its folder cannot be read.
inline std::filesystem::path projectRoot(const std::filesystem::path& project) {
    std::error_code ec;
    if (project.empty()) return {};
    std::filesystem::path root = std::filesystem::weakly_canonical(project, ec);
    return ec ? std::filesystem::path{} : root;
}

// Why a script may not open `name`, looked up under `base`, in the project whose
// projectRoot() is `root`; empty if it may. `name` is the whole Lua string, NULs
// included.
inline std::string refuse(const std::filesystem::path& root, const std::filesystem::path& base,
                          std::string_view name) {
    namespace fs = std::filesystem;
    if (root.empty()) return "there is no project (or its folder cannot be read), so a script opens no file";
    if (base.empty()) return "nothing here loads this kind of file";
    if (name.empty()) return "the path is empty";
    if (name.find('\0') != std::string_view::npos) return "the path has a NUL in it";
    if (name.front() == '/' || name.front() == '\\') return "the path is absolute: a path inside the project is needed";
    if (name.find(':') != std::string_view::npos) return "the path has a ':' (a drive, a URL or a stream)";
    for (size_t at = 0; at <= name.size();) {
        const size_t end = std::min(name.find_first_of("/\\", at), name.size());
        const std::string_view part = name.substr(at, end - at);
        if (part == "..") return "the path has a '..' part: a path inside the project is needed";
        if (isWindowsDeviceName(part)) return "'" + std::string(part) + "' names a device on Windows";
        at = end + 1;
    }
    std::error_code ec;
    const fs::path full = base / fs::path(std::string(name));
    const fs::file_status st = fs::status(full, ec);   // links followed
    if (fs::exists(st)) {
        const fs::path real = fs::canonical(full, ec);
        if (ec || !inside(root, real)) return "the file is outside the project (through a link)";
        if (!fs::is_regular_file(st)) return "it is not an ordinary file (a device, a pipe or a folder)";
        return {};
    }
    if (fs::is_symlink(fs::symlink_status(full, ec))) return "it is a link to nothing";
    const fs::path where = fs::weakly_canonical(full, ec);
    if (ec || !inside(root, where)) return "the path leads outside the project";
    return {};
}

}  // namespace script_paths
