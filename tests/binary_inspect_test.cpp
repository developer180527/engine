// ── binary_inspect_test — the min OS read back from what was built ──────────
//
// engine_build's verify stage reads each shipped binary instead of trusting the
// flags it passed (build-pipeline.md §3): the min OS of every Mach-O slice, the
// highest GLIBC_ symbol an ELF needs, its RUNPATH. A library built for a newer
// OS than the game declares is the mutation verify exists to catch (WO-127):
// the game installs on an older Mac and dies at launch. So the readers are
// held here on binaries built byte by byte, and on mutations of them, since a
// shipped folder may hold anything.
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include "core/os/os_system.h"
#include "tools/packaging/binary_inspect.h"
#include "tools/packaging/build_layout.h"

static int g_failures = 0;
#define CHECK(cond, ...) do {                                          \
    if (!(cond)) { std::printf("  FAIL  " __VA_ARGS__);                \
                   std::printf("\n"); ++g_failures; }                  \
    else { std::printf("  ok    " __VA_ARGS__); std::printf("\n"); }   \
} while (0)

using Bytes = std::vector<uint8_t>;

static void le32(Bytes& b, uint32_t v) { for (int i = 0; i < 4; ++i) b.push_back((uint8_t)(v >> (8 * i))); }
static void le16(Bytes& b, uint16_t v) { b.push_back((uint8_t)v); b.push_back((uint8_t)(v >> 8)); }
static void le64(Bytes& b, uint64_t v) { for (int i = 0; i < 8; ++i) b.push_back((uint8_t)(v >> (8 * i))); }
static void be32(Bytes& b, uint32_t v) { for (int i = 3; i >= 0; --i) b.push_back((uint8_t)(v >> (8 * i))); }
static void put32(Bytes& b, size_t at, uint32_t v) { for (int i = 0; i < 4; ++i) b[at + i] = (uint8_t)(v >> (8 * i)); }
static void put64(Bytes& b, size_t at, uint64_t v) { for (int i = 0; i < 8; ++i) b[at + i] = (uint8_t)(v >> (8 * i)); }

constexpr uint32_t kArm64 = 0x0100000C, kX86_64 = 0x01000007;
static uint32_t ver(unsigned maj, unsigned min, unsigned patch = 0) { return (maj << 16) | (min << 8) | patch; }

// A thin 64-bit Mach-O executable with one version command.
static Bytes macho(uint32_t cpu, uint32_t minos, bool legacy = false) {
    Bytes b;
    le32(b, 0xfeedfacf); le32(b, cpu); le32(b, 0); le32(b, 2);   // MH_MAGIC_64, MH_EXECUTE
    le32(b, 1); le32(b, legacy ? 16 : 24); le32(b, 0); le32(b, 0);
    if (legacy) { le32(b, 0x24); le32(b, 16); le32(b, minos); le32(b, minos); }               // LC_VERSION_MIN_MACOSX
    else { le32(b, 0x32); le32(b, 24); le32(b, 1); le32(b, minos); le32(b, minos); le32(b, 0); }   // LC_BUILD_VERSION
    return b;
}

// A universal binary of the given slices, each at a 4 KiB boundary.
static Bytes fat(const std::vector<Bytes>& slices, const std::vector<uint32_t>& cpus) {
    Bytes b;
    be32(b, 0xcafebabe); be32(b, (uint32_t)slices.size());
    uint32_t off = 4096;
    for (size_t i = 0; i < slices.size(); ++i) {
        be32(b, cpus[i]); be32(b, 0); be32(b, off); be32(b, (uint32_t)slices[i].size()); be32(b, 12);
        off += 4096;
    }
    for (size_t i = 0; i < slices.size(); ++i) {
        b.resize(4096 * (i + 1), 0);
        b.insert(b.end(), slices[i].begin(), slices[i].end());
    }
    return b;
}

// An ELF64 with a .dynstr, a .gnu.version_r naming `glibcs`, and a .dynamic
// with DT_RUNPATH (when `runpath` is not empty).
static Bytes elf(const std::vector<std::string>& glibcs, const std::string& runpath) {
    Bytes b(64, 0);
    std::memcpy(b.data(), "\x7f" "ELF", 4);
    b[4] = 2; b[5] = 1; b[6] = 1;
    // .dynstr
    std::string str(1, '\0');
    const uint32_t libc = (uint32_t)str.size(); str += "libc.so.6"; str += '\0';
    std::vector<uint32_t> names;
    for (const auto& g : glibcs) { names.push_back((uint32_t)str.size()); str += g; str += '\0'; }
    const uint32_t rp = (uint32_t)str.size(); str += runpath; str += '\0';
    const uint64_t strOff = b.size();
    b.insert(b.end(), str.begin(), str.end());
    while (b.size() % 8) b.push_back(0);
    // .gnu.version_r: one Verneed, one Vernaux per name
    const uint64_t vnOff = b.size();
    le16(b, 1); le16(b, (uint16_t)names.size()); le32(b, libc); le32(b, 16); le32(b, 0);
    for (size_t i = 0; i < names.size(); ++i) {
        le32(b, 0); le16(b, 0); le16(b, (uint16_t)(i + 2)); le32(b, names[i]); le32(b, i + 1 < names.size() ? 16 : 0);
    }
    const uint64_t vnSize = b.size() - vnOff;
    // .dynamic
    const uint64_t dynOff = b.size();
    le64(b, 1); le64(b, libc);                        // DT_NEEDED
    if (!runpath.empty()) { le64(b, 29); le64(b, rp); }   // DT_RUNPATH
    le64(b, 0); le64(b, 0);                           // DT_NULL
    const uint64_t dynSize = b.size() - dynOff;
    // section headers: null, .dynstr, .gnu.version_r, .dynamic
    const uint64_t shoff = b.size();
    auto sh = [&](uint32_t type, uint64_t off, uint64_t size, uint32_t link) {
        const size_t at = b.size();
        b.resize(at + 64, 0);
        put32(b, at + 4, type); put64(b, at + 24, off); put64(b, at + 32, size); put32(b, at + 40, link);
    };
    sh(0, 0, 0, 0);
    sh(3, strOff, str.size(), 0);
    sh(0x6ffffffe, vnOff, vnSize, 1);
    sh(6, dynOff, dynSize, 1);
    put64(b, 0x28, shoff);
    b[0x3a] = 64; b[0x3b] = 0; b[0x3c] = 4; b[0x3d] = 0;
    return b;
}

static Bytes pe(uint16_t major, uint16_t minor) {
    Bytes b(0x40, 0);
    b[0] = 'M'; b[1] = 'Z'; put32(b, 0x3c, 0x40);
    b.insert(b.end(), {'P', 'E', 0, 0});
    b.resize(0x40 + 24, 0);
    le16(b, 0x20b);
    b.resize(0x40 + 24 + 96, 0);
    b[0x40 + 24 + 48] = (uint8_t)major; b[0x40 + 24 + 50] = (uint8_t)minor;
    return b;
}

static void machoReads() {
    std::printf("-- Mach-O: the min OS of every slice --\n");
    std::vector<pkg::MachOSlice> s;
    CHECK(pkg::machoMinOs(macho(kArm64, ver(13, 0)), s) && s.size() == 1 && s[0].arch == "arm64" &&
              s[0].minOs == "13.0" && s[0].platform == 1,
          "a thin arm64 binary for macOS 13.0 reads as such");
    CHECK(pkg::machoMinOs(macho(kX86_64, ver(10, 15, 4), true), s) && s.size() == 1 && s[0].arch == "x86_64" &&
              s[0].minOs == "10.15.4",
          "an old LC_VERSION_MIN_MACOSX binary reads too (10.15.4)");
    CHECK(pkg::machoMinOs(fat({macho(kArm64, ver(11, 0)), macho(kX86_64, ver(10, 13))}, {kArm64, kX86_64}), s) &&
              s.size() == 2 && s[0].minOs == "11.0" && s[1].minOs == "10.13",
          "a universal binary reads each slice");
    CHECK(!pkg::isMachO(Bytes{'h', 'i'}) && !pkg::machoMinOs(Bytes{}, s), "a data file is not Mach-O");

    // This test itself, on a Mac: built by this tree's compiler, it has one.
    const auto self = engine::os::executablePath();
    std::FILE* f = std::fopen(self.string().c_str(), "rb");
    Bytes me;
    if (f) {
        uint8_t buf[65536];
        size_t n;
        while ((n = std::fread(buf, 1, sizeof buf, f)) > 0) me.insert(me.end(), buf, buf + n);
        std::fclose(f);
    }
#if defined(__APPLE__)
    CHECK(pkg::machoMinOs(me, s) && !s.empty() && !s[0].minOs.empty(), "this test's own binary carries a min OS (%s)",
          s.empty() ? "none" : s[0].minOs.c_str());
#else
    CHECK(!pkg::isMachO(me), "this test's own binary is not Mach-O here");
#endif
}

static void minOsCheck() {
    std::printf("-- verify's min OS check, and the mutation it exists for --\n");
    pkg::OsVersion target;
    pkg::parseOsVersion("13.0", target);
    CHECK(pkg::checkMachO(macho(kArm64, ver(13, 0)), "game", target, {"arm64"}).empty(), "a binary at the min OS passes");
    CHECK(pkg::checkMachO(macho(kArm64, ver(11, 0)), "libkit.dylib", target, {}).empty(),
          "a library for an older OS passes: it runs on the newer one");
    const std::string newer = pkg::checkMachO(macho(kArm64, ver(14, 2)), "libkit.dylib", target, {});
    CHECK(newer.find("libkit.dylib") != std::string::npos && newer.find("14.2") != std::string::npos &&
              newer.find("13.0") != std::string::npos,
          "THE MUTATION: one library built for a newer OS fails, naming it (%s)", newer.c_str());
    const std::string slice = pkg::checkMachO(
        fat({macho(kArm64, ver(13, 0)), macho(kX86_64, ver(15, 0))}, {kArm64, kX86_64}), "game", target, {});
    CHECK(!slice.empty() && slice.find("x86_64") != std::string::npos, "one newer slice of a universal binary fails (%s)",
          slice.c_str());
    const std::string arch = pkg::checkMachO(macho(kArm64, ver(13, 0)), "game", target, {"arm64", "x86_64"});
    CHECK(arch.find("no x86_64 slice") != std::string::npos, "an arch that was asked for and is missing fails (%s)",
          arch.c_str());
    CHECK(pkg::checkMachO(Bytes{'d', 'a', 't', 'a'}, "readme", target, {}).empty(), "a data file is not judged");
    Bytes none = macho(kArm64, ver(13, 0));
    put32(none, 32, 0x19);   // the version command becomes something else (LC_SEGMENT_64)
    CHECK(!pkg::checkMachO(none, "game", target, {}).empty(), "a Mach-O with no min OS at all fails");
}

static void elfReads() {
    std::printf("-- ELF: the highest glibc, the RUNPATH --\n");
    std::string v;
    CHECK(pkg::elfMaxGlibc(elf({"GLIBC_2.2.5", "GLIBC_2.17", "GLIBC_2.4"}, ""), v) && v == "2.17",
          "the highest GLIBC_ version is found, as numbers (2.17 > 2.4) (%s)", v.c_str());
    CHECK(pkg::elfMaxGlibc(elf({"GLIBCXX_3.4", "GCC_3.0"}, ""), v) && v.empty(), "no GLIBC_ symbol: none");
    std::string rp;
    CHECK(pkg::elfRunpath(elf({"GLIBC_2.17"}, "$ORIGIN/lib"), rp) && rp == "$ORIGIN/lib", "DT_RUNPATH is read (%s)",
          rp.c_str());
    CHECK(pkg::elfRunpath(elf({"GLIBC_2.17"}, ""), rp) && rp.empty(), "no RUNPATH: empty");
    CHECK(!pkg::elfMaxGlibc(macho(kArm64, ver(13, 0)), v) && !pkg::elfRunpath(Bytes{}, rp), "a Mach-O is not ELF");

    pkg::OsVersion floor;
    pkg::parseOsVersion("glibc-2.31", floor);
    std::string found;
    CHECK(pkg::checkGlibc(elf({"GLIBC_2.17", "GLIBC_2.28"}, ""), "game", floor, found).empty() && found == "2.28",
          "a game needing glibc 2.28 runs on a 2.31 floor");
    const std::string host = pkg::checkGlibc(elf({"GLIBC_2.17", "GLIBC_2.34"}, ""), "game", floor, found);
    CHECK(host.find("2.34") != std::string::npos && host.find("glibc-2.31") != std::string::npos,
          "THE MUTATION: a game built on a newer host (2.34) fails the 2.31 floor (%s)", host.c_str());
}

static void peReads() {
    std::printf("-- PE: the subsystem version --\n");
    std::string v;
    CHECK(pkg::peSubsystemVersion(pe(10, 0), v) && v == "10.0", "a PE's subsystem version reads (%s)", v.c_str());
    CHECK(!pkg::peSubsystemVersion(macho(kArm64, ver(13, 0)), v), "a Mach-O is not PE");
}

// Mutations: a shipped folder may hold anything, and verify reads all of it.
// Every reader either answers or refuses; under ASan, nothing reads out of
// bounds and no chain loops forever.
static void hostile() {
    std::printf("-- mutated binaries never crash a reader --\n");
    const std::vector<Bytes> seeds = {
        macho(kArm64, ver(13, 0)), macho(kX86_64, ver(10, 15), true),
        fat({macho(kArm64, ver(11, 0)), macho(kX86_64, ver(10, 13))}, {kArm64, kX86_64}),
        elf({"GLIBC_2.17", "GLIBC_2.34"}, "$ORIGIN/lib"), pe(6, 0)};
    uint64_t x = 0x9e3779b97f4a7c15ull;
    auto rnd = [&] { x ^= x << 13; x ^= x >> 7; x ^= x << 17; return x; };
    size_t cases = 0;
    pkg::OsVersion target;
    pkg::parseOsVersion("13.0", target);
    for (const Bytes& seed : seeds)
        for (int i = 0; i < 3000; ++i) {
            Bytes m = seed;
            const int edits = 1 + (int)(rnd() % 4);
            for (int e = 0; e < edits && !m.empty(); ++e) {
                const size_t at = rnd() % m.size();
                switch (rnd() % 4) {
                    case 0: m[at] = (uint8_t)rnd(); break;
                    case 1: m.resize(at); break;
                    case 2: if (at + 4 <= m.size()) put32(m, at, (uint32_t)rnd()); break;   // a huge count or offset
                    default: if (at + 4 <= m.size()) put32(m, at, 0xffffffffu); break;
                }
            }
            std::vector<pkg::MachOSlice> s;
            std::string v;
            pkg::machoMinOs(m, s);
            pkg::elfMaxGlibc(m, v);
            pkg::elfRunpath(m, v);
            pkg::peSubsystemVersion(m, v);
            pkg::checkMachO(m, "m", target, {"arm64"});
            ++cases;
        }
    CHECK(cases == seeds.size() * 3000, "%zu mutated binaries read without a crash", cases);
}

int main() {
    machoReads();
    minOsCheck();
    elfReads();
    peReads();
    hostile();
    if (g_failures) {
        std::printf("\nbinary_inspect_test: %d check(s) FAILED\n", g_failures);
        return 1;
    }
    std::printf("\nbinary_inspect_test: all checks passed\n");
    return 0;
}
