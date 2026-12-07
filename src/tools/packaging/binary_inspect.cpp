#include "tools/packaging/binary_inspect.h"

#include <algorithm>
#include <cstdio>
#include <cstring>

namespace pkg {
namespace {

// A bounds-checked view: every read says whether it fit.
struct View {
    const std::vector<uint8_t>& b;
    bool be = false;   // big-endian (fat headers are)

    bool fits(uint64_t off, uint64_t n) const { return off <= b.size() && n <= b.size() - off; }
    bool u16(uint64_t off, uint16_t& v) const {
        if (!fits(off, 2)) return false;
        v = be ? (uint16_t)(b[off] << 8 | b[off + 1]) : (uint16_t)(b[off] | b[off + 1] << 8);
        return true;
    }
    bool u32(uint64_t off, uint32_t& v) const {
        if (!fits(off, 4)) return false;
        v = be ? (uint32_t)b[off] << 24 | (uint32_t)b[off + 1] << 16 | (uint32_t)b[off + 2] << 8 | b[off + 3]
               : (uint32_t)b[off] | (uint32_t)b[off + 1] << 8 | (uint32_t)b[off + 2] << 16 | (uint32_t)b[off + 3] << 24;
        return true;
    }
    bool u64(uint64_t off, uint64_t& v) const {
        uint32_t lo = 0, hi = 0;
        if (be) { if (!u32(off, hi) || !u32(off + 4, lo)) return false; }
        else    { if (!u32(off, lo) || !u32(off + 4, hi)) return false; }
        v = (uint64_t)hi << 32 | lo;
        return true;
    }
};

constexpr uint32_t kMhMagic64 = 0xfeedfacf, kMhMagic = 0xfeedface;
constexpr uint32_t kFatMagic = 0xcafebabe, kFatMagic64 = 0xcafebabf;
constexpr uint32_t kLcBuildVersion = 0x32, kLcVersionMinMacosx = 0x24;

std::string archName(uint32_t cputype) {
    switch (cputype) {
        case 0x0100000c: return "arm64";
        case 0x01000007: return "x86_64";
        case 7:          return "i386";
        case 12:         return "arm";
        default:         return "cputype " + std::to_string(cputype);
    }
}

// One thin Mach-O at [base, base+size).
bool thinMinOs(const std::vector<uint8_t>& b, uint64_t base, uint64_t size, std::vector<MachOSlice>& out) {
    View v{b, false};
    if (!v.fits(base, size)) return false;
    uint32_t magic = 0;
    if (!v.u32(base, magic) || (magic != kMhMagic64 && magic != kMhMagic)) return false;
    uint32_t cputype = 0, ncmds = 0, sizeofcmds = 0;
    if (!v.u32(base + 4, cputype) || !v.u32(base + 16, ncmds) || !v.u32(base + 20, sizeofcmds)) return false;
    const uint64_t header = magic == kMhMagic64 ? 32 : 28;
    if (sizeofcmds > size - std::min<uint64_t>(size, header)) return false;
    uint64_t off = base + header;
    const uint64_t end = off + sizeofcmds;
    for (uint32_t i = 0; i < ncmds && off < end; ++i) {
        uint32_t cmd = 0, cmdsize = 0;
        if (!v.u32(off, cmd) || !v.u32(off + 4, cmdsize) || cmdsize < 8 || off + cmdsize > end) return false;
        if (cmd == kLcBuildVersion && cmdsize >= 24) {
            uint32_t platform = 0, minos = 0;
            if (!v.u32(off + 8, platform) || !v.u32(off + 12, minos)) return false;
            out.push_back({archName(cputype), platform, machoVersionText(minos)});
            return true;
        }
        if (cmd == kLcVersionMinMacosx && cmdsize >= 16) {
            uint32_t version = 0;
            if (!v.u32(off + 8, version)) return false;
            out.push_back({archName(cputype), 1, machoVersionText(version)});
            return true;
        }
        off += cmdsize;
    }
    return false;
}

}  // namespace

std::string machoVersionText(uint32_t v) {
    const unsigned x = v >> 16, y = (v >> 8) & 0xff, z = v & 0xff;
    std::string s = std::to_string(x) + "." + std::to_string(y);
    if (z) s += "." + std::to_string(z);
    return s;
}

bool isMachO(const std::vector<uint8_t>& b) {
    View le{b, false}, be{b, true};
    uint32_t m = 0, mb = 0;
    if (!le.u32(0, m) || !be.u32(0, mb)) return false;
    return m == kMhMagic64 || m == kMhMagic || mb == kFatMagic || mb == kFatMagic64;
}

bool machoMinOs(const std::vector<uint8_t>& b, std::vector<MachOSlice>& out) {
    out.clear();
    View be{b, true};
    uint32_t magic = 0;
    if (!be.u32(0, magic)) return false;
    if (magic == kFatMagic || magic == kFatMagic64) {
        // A fat header is big-endian; Java class files share 0xcafebabe, and
        // their "arch count" is a version number in the 40s: more than 32
        // slices is not a binary.
        uint32_t n = 0;
        if (!be.u32(4, n) || n == 0 || n > 32) return false;
        const uint64_t entry = magic == kFatMagic64 ? 32 : 20;
        for (uint32_t i = 0; i < n; ++i) {
            const uint64_t at = 8 + i * entry;
            uint64_t off = 0, size = 0;
            if (magic == kFatMagic64) {
                if (!be.u64(at + 8, off) || !be.u64(at + 16, size)) return false;
            } else {
                uint32_t o = 0, s = 0;
                if (!be.u32(at + 8, o) || !be.u32(at + 12, s)) return false;
                off = o; size = s;
            }
            if (!thinMinOs(b, off, size, out)) return false;
        }
        return !out.empty();
    }
    return thinMinOs(b, 0, b.size(), out);
}

bool elfMaxGlibc(const std::vector<uint8_t>& b, std::string& out) {
    out.clear();
    View v{b, false};
    if (!v.fits(0, 64) || std::memcmp(b.data(), "\x7f" "ELF", 4) != 0) return false;
    if (b[4] != 2 || b[5] != 1) return false;   // ELFCLASS64, little-endian
    uint64_t shoff = 0;
    uint16_t shentsize = 0, shnum = 0;
    if (!v.u64(0x28, shoff) || !v.u16(0x3a, shentsize) || !v.u16(0x3c, shnum)) return false;
    if (shentsize < 64 || !v.fits(shoff, (uint64_t)shentsize * shnum)) return false;

    auto section = [&](uint16_t i, uint32_t& type, uint64_t& off, uint64_t& size, uint32_t& link) {
        const uint64_t s = shoff + (uint64_t)i * shentsize;
        return v.u32(s + 4, type) && v.u64(s + 24, off) && v.u64(s + 32, size) && v.u32(s + 40, link);
    };
    constexpr uint32_t kShtGnuVerneed = 0x6ffffffe;
    unsigned bestMaj = 0, bestMin = 0;
    bool any = false;
    for (uint16_t i = 0; i < shnum; ++i) {
        uint32_t type = 0, link = 0;
        uint64_t off = 0, size = 0;
        if (!section(i, type, off, size, link)) return false;
        if (type != kShtGnuVerneed) continue;
        uint32_t stype = 0, slink = 0;
        uint64_t stroff = 0, strsize = 0;
        if (link >= shnum || !section((uint16_t)link, stype, stroff, strsize, slink) || !v.fits(stroff, strsize) ||
            !v.fits(off, size))
            return false;
        auto name = [&](uint32_t at, std::string& s) {
            if (at >= strsize) return false;
            const uint64_t p = stroff + at;
            const void* nul = std::memchr(b.data() + p, 0, (size_t)(strsize - at));
            if (!nul) return false;
            s.assign((const char*)b.data() + p);
            return true;
        };
        uint64_t vn = off;
        for (int guard = 0; guard < 4096; ++guard) {   // a hostile chain may loop
            uint16_t cnt = 0;
            uint32_t aux = 0, next = 0;
            if (!v.u16(vn + 2, cnt) || !v.u32(vn + 8, aux) || !v.u32(vn + 12, next)) return false;
            uint64_t va = vn + aux;
            for (uint16_t k = 0; k < cnt; ++k) {
                uint32_t vname = 0, vnext = 0;
                if (!v.u32(va + 8, vname) || !v.u32(va + 12, vnext)) return false;
                std::string s;
                if (!name(vname, s)) return false;
                unsigned maj = 0, min = 0;
                if (std::sscanf(s.c_str(), "GLIBC_%u.%u", &maj, &min) >= 1) {
                    if (!any || maj > bestMaj || (maj == bestMaj && min > bestMin)) { bestMaj = maj; bestMin = min; }
                    any = true;
                }
                if (!vnext) break;
                va += vnext;
            }
            if (!next) break;
            vn += next;
        }
    }
    if (any) out = std::to_string(bestMaj) + "." + std::to_string(bestMin);
    return true;
}

bool elfRunpath(const std::vector<uint8_t>& b, std::string& out) {
    out.clear();
    View v{b, false};
    if (!v.fits(0, 64) || std::memcmp(b.data(), "\x7f" "ELF", 4) != 0) return false;
    if (b[4] != 2 || b[5] != 1) return false;   // ELFCLASS64, little-endian
    uint64_t shoff = 0;
    uint16_t shentsize = 0, shnum = 0;
    if (!v.u64(0x28, shoff) || !v.u16(0x3a, shentsize) || !v.u16(0x3c, shnum)) return false;
    if (shentsize < 64 || !v.fits(shoff, (uint64_t)shentsize * shnum)) return false;
    auto section = [&](uint16_t i, uint32_t& type, uint64_t& off, uint64_t& size, uint32_t& link) {
        const uint64_t s = shoff + (uint64_t)i * shentsize;
        return v.u32(s + 4, type) && v.u64(s + 24, off) && v.u64(s + 32, size) && v.u32(s + 40, link);
    };
    constexpr uint32_t kShtDynamic = 6;
    constexpr uint64_t kDtNull = 0, kDtRpath = 15, kDtRunpath = 29;
    for (uint16_t i = 0; i < shnum; ++i) {
        uint32_t type = 0, link = 0;
        uint64_t off = 0, size = 0;
        if (!section(i, type, off, size, link)) return false;
        if (type != kShtDynamic) continue;
        uint32_t stype = 0, slink = 0;
        uint64_t stroff = 0, strsize = 0;
        if (link >= shnum || !section((uint16_t)link, stype, stroff, strsize, slink) || !v.fits(stroff, strsize) ||
            !v.fits(off, size))
            return false;
        std::string rpath;
        for (uint64_t at = off; at + 16 <= off + size; at += 16) {
            uint64_t tag = 0, val = 0;
            if (!v.u64(at, tag) || !v.u64(at + 8, val)) return false;
            if (tag == kDtNull) break;
            if (tag != kDtRunpath && tag != kDtRpath) continue;
            if (val >= strsize) return false;
            const void* nul = std::memchr(b.data() + stroff + val, 0, (size_t)(strsize - val));
            if (!nul) return false;
            const std::string str((const char*)b.data() + stroff + val);
            if (tag == kDtRunpath) out = str;   // RUNPATH wins over RPATH, as in ld.so
            else rpath = str;
        }
        if (out.empty()) out = rpath;
        return true;
    }
    return true;   // static: no dynamic section, no runpath
}

bool peSubsystemVersion(const std::vector<uint8_t>& b, std::string& out) {
    View v{b, false};
    uint32_t lfanew = 0;
    if (!v.fits(0, 64) || b[0] != 'M' || b[1] != 'Z' || !v.u32(0x3c, lfanew)) return false;
    if (!v.fits(lfanew, 24) || std::memcmp(b.data() + lfanew, "PE\0\0", 4) != 0) return false;
    const uint64_t opt = (uint64_t)lfanew + 24;
    uint16_t magic = 0, major = 0, minor = 0;
    if (!v.u16(opt, magic) || (magic != 0x10b && magic != 0x20b)) return false;
    if (!v.u16(opt + 48, major) || !v.u16(opt + 50, minor)) return false;
    out = std::to_string(major) + "." + std::to_string(minor);
    return true;
}

}  // namespace pkg
