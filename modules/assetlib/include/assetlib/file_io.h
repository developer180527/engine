#pragma once
// ── Where assetlib's readers get their bytes (WO-128) ───────────────────────
// Every cooked-format reader (scene, mesh, texture, material, shader) reads
// its whole file through readFile and parses from memory. A host that keeps
// its content somewhere other than loose files (the engine's packs,
// core/content/content_mount.h) installs a reader; with none, it is the disk.
//
// The reader is a plain function, set once at boot before any read: no lock,
// and no state a reader could carry between calls.

#include <cstdint>
#include <filesystem>
#include <vector>

namespace assetlib {

using FileReader = bool (*)(const std::filesystem::path& path, std::vector<uint8_t>& out);

// nullptr restores the disk.
void setFileReader(FileReader reader);
// The whole file, through the installed reader. False: absent or unreadable.
bool readFile(const std::filesystem::path& path, std::vector<uint8_t>& out);
// The disk, whatever is installed.
bool readFileFromDisk(const std::filesystem::path& path, std::vector<uint8_t>& out);

}  // namespace assetlib
