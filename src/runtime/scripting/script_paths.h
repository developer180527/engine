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

// A folder as refuse() needs it: links resolved. The caller works it out once
// per folder, not on every call: a script asking for a file a million times
// paid two realpaths of folders that never change (CI 48999601099). Empty if
// `folder` is empty or cannot be read.
inline std::filesystem::path resolved(const std::filesystem::path& folder) {
    std::error_code ec;
    if (folder.empty()) return {};
    std::filesystem::path r = std::filesystem::weakly_canonical(folder, ec);
    return ec ? std::filesystem::path{} : r;
}

// Why a script may not open `name`, looked up under `base`, in the project at
// `root`, both resolved(); empty if it may. `name` is the whole Lua string, NULs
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
    // As few calls as answer it: one lstat for a name that is not there, one
    // more (realpath) for one that is or whose folder is.
    const fs::file_status ls = fs::symlink_status(full, ec);
    const fs::file_status st = fs::is_symlink(ls) ? fs::status(full, ec) : ls;   // links followed
    if (fs::exists(st)) {
        const fs::path real = fs::canonical(full, ec);
        if (ec || !inside(root, real)) return "the file is outside the project (through a link)";
        if (!fs::is_regular_file(st)) return "it is not an ordinary file (a device, a pipe or a folder)";
        return {};
    }
    if (fs::is_symlink(ls)) return "it is a link to nothing";
    // Not there, and not a link (lstat said so). A bare name is where it says,
    // `base` being resolved already: no call at all. Otherwise its folder,
    // links resolved, and its name; a folder not there either: the long way.
    fs::path where;
    ec.clear();   // lstat of a name not there set it
    if (name.find_first_of("/\\") == std::string_view::npos) where = full;
    else if (where = fs::canonical(full.parent_path(), ec); !ec) where /= full.filename();
    else where = fs::weakly_canonical(full, ec);
    if (ec || !inside(root, where)) return "the path leads outside the project";
    return {};
}

}  // namespace script_paths
