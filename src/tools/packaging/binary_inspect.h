#pragma once
// ── What a finished binary actually needs (WO-127, build-pipeline.md §3) ─────
// The min OS a project asks for is a wish until the binary says so. These read
// it back from the bytes, with no tool (otool, objdump, dumpbin) on the path:
//   Mach-O  LC_BUILD_VERSION / LC_VERSION_MIN_MACOSX per arch, thin or fat
//   ELF     the highest GLIBC_x.y a 64-bit little-endian binary needs
//   PE      the optional header's subsystem version
// Every reader is bounds-checked: a truncated or hostile file is an answer of
// "unreadable", never a read past the buffer (binary_inspect_test fuzzes them).

#include <cstdint>
#include <string>
#include <vector>

namespace pkg {

struct MachOSlice {
    std::string arch;       // "arm64", "x86_64", or "cputype <n>"
    uint32_t    platform;   // LC_BUILD_VERSION's (1 macOS, 2 iOS, ...); 1 for LC_VERSION_MIN_MACOSX
    std::string minOs;      // "13.0", "11.0.1"
};
// False: not Mach-O, or no slice says its min OS.
bool machoMinOs(const std::vector<uint8_t>& bytes, std::vector<MachOSlice>& out);
// True when the bytes start with a Mach-O or fat magic.
bool isMachO(const std::vector<uint8_t>& bytes);

// "2.31"; "" when the binary needs no versioned glibc symbol. False: not a
// readable 64-bit little-endian ELF.
bool elfMaxGlibc(const std::vector<uint8_t>& bytes, std::string& out);

// "10.0"; false: not a readable PE.
// An ELF64 executable's DT_RUNPATH (else DT_RPATH), "" when it has neither.
// False when the bytes are not an ELF64 little-endian file or are damaged.
bool elfRunpath(const std::vector<uint8_t>& bytes, std::string& out);
bool peSubsystemVersion(const std::vector<uint8_t>& bytes, std::string& out);

// Mach-O's packed version, xxxx.yy.zz, as "x.y" or "x.y.z" (z dropped when 0).
std::string machoVersionText(uint32_t v);

}  // namespace pkg
