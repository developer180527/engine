#include "tools/packaging/build_layout.h"

#include <algorithm>
#include <cstdio>
#include <fstream>

#include "tools/packaging/binary_inspect.h"

#include "common/xxhash.h"   // zstd's, ZSTD_-prefixed

namespace fs = std::filesystem;

namespace pkg {

bool layoutImplemented(const std::string& step) { return step == "apple-bundle" || step == "flat-folder"; }

namespace {
// "{executable}.exe" -> "TheGame.exe"
std::string expand(std::string s, const BuildSettings& b) {
    auto rep = [&](const std::string& key, const std::string& v) {
        for (size_t at; (at = s.find(key)) != std::string::npos;) s.replace(at, key.size(), v);
    };
    rep("{executable}", b.executable);
    rep("{appId}", b.appId);
    return s;
}
std::string field(const Target& t, const char* key) {
    const auto& l = t.profile->layout;
    const auto it = l.find(key);
    return it != l.end() && it->is_string() ? it->get<std::string>() : std::string{};
}
std::string xmlEscape(const std::string& s) {
    std::string o;
    for (char c : s) {
        switch (c) {
            case '&': o += "&amp;"; break;
            case '<': o += "&lt;"; break;
            case '>': o += "&gt;"; break;
            case '"': o += "&quot;"; break;
            default: o += c;
        }
    }
    return o;
}
}  // namespace

bool layoutFor(const Target& t, const BuildSettings& s, const fs::path& outDir, Layout& out, std::string& why) {
    out = {};
    const std::string step = t.profile->layoutStep;
    if (!layoutImplemented(step)) {
        why = "the " + t.platform + " layout step '" + step + "' is not built yet";
        return false;
    }
    if (step == "apple-bundle") {
        out.root = outDir / (s.executable + ".app");
        out.executable = out.root / expand(field(t, "executable"), s);
        out.libraries = out.root / field(t, "libraries");
        out.content = out.root / field(t, "content");
        out.metadata = out.root / field(t, "metadata");
    } else {   // flat-folder
        out.root = outDir / s.executable;
        out.executable = out.root / expand(field(t, "executable"), s);
        out.libraries = out.root / field(t, "libraries");
        out.content = out.root / field(t, "content");
    }
    for (const fs::path* p : {&out.executable, &out.libraries, &out.content})
        if (p->lexically_normal().lexically_relative(out.root).empty() ||
            *p->lexically_normal().lexically_relative(out.root).begin() == "..") {
            why = "the " + t.platform + " profile's layout puts a part outside the package";
            return false;
        }
    out.libraries = out.libraries.lexically_normal();
    out.content = out.content.lexically_normal();
    return true;
}

std::string kitModulePath(const Layout& l, const std::string& libraryFileName) {
    return (l.libraries / libraryFileName).lexically_normal().lexically_relative(l.content).generic_string();
}

std::string infoPlist(const Target& t, const BuildSettings& s, const std::string& build, bool hasIcon) {
    std::string p =
        "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
        "<!DOCTYPE plist PUBLIC \"-//Apple//DTD PLIST 1.0//EN\" \"http://www.apple.com/DTDs/PropertyList-1.0.dtd\">\n"
        "<plist version=\"1.0\">\n<dict>\n";
    auto kv = [&](const char* k, const std::string& v) {
        p += "\t<key>" + std::string(k) + "</key>\n\t<string>" + xmlEscape(v) + "</string>\n";
    };
    auto kb = [&](const char* k, bool v) {
        p += "\t<key>" + std::string(k) + "</key>\n\t<" + (v ? "true" : "false") + "/>\n";
    };
    kv("CFBundleDevelopmentRegion", "en");
    kv("CFBundleDisplayName", s.name);
    kv("CFBundleExecutable", s.executable);
    if (hasIcon) kv("CFBundleIconFile", "AppIcon");
    kv("CFBundleIdentifier", s.appId);
    kv("CFBundleInfoDictionaryVersion", "6.0");
    kv("CFBundleName", s.name.substr(0, 15));   // the menu's short name: Apple's limit
    kv("CFBundlePackageType", "APPL");
    kv("CFBundleShortVersionString", s.version);
    p += "\t<key>CFBundleSupportedPlatforms</key>\n\t<array>\n\t\t<string>MacOSX</string>\n\t</array>\n";
    kv("CFBundleVersion", build);
    kv("LSApplicationCategoryType", "public.app-category.games");
    kv("LSMinimumSystemVersion", t.minOs.text());
    kb("NSHighResolutionCapable", true);
    if (!s.company.empty()) kv("NSHumanReadableCopyright", "© " + s.company);
    p += "</dict>\n</plist>\n";
    return p;
}

std::string packageFileName(const Target& t, const BuildSettings& s, const std::string& ext) {
    std::string archs;
    for (const std::string& a : t.archs) archs += (archs.empty() ? "" : "+") + a;
    return s.executable + "-" + s.version + "-" + t.platform + "-" + archs + "." + ext;
}

bool fileHash(const fs::path& file, uint64_t& out) {
    out = 0;
    std::ifstream f(file, std::ios::binary);
    if (!f) return false;
    XXH64_state_t* st = XXH64_createState();
    XXH64_reset(st, 0);
    std::vector<char> buf(1 << 20);
    while (f) {
        f.read(buf.data(), (std::streamsize)buf.size());
        if (f.gcount() > 0) XXH64_update(st, buf.data(), (size_t)f.gcount());
    }
    out = XXH64_digest(st);
    XXH64_freeState(st);
    return true;
}

std::vector<TreeEntry> treeDigest(const fs::path& dir) {
    std::vector<TreeEntry> out;
    std::error_code ec;
    for (auto it = fs::recursive_directory_iterator(dir, ec); !ec && it != fs::recursive_directory_iterator();
         it.increment(ec)) {
        if (it->is_symlink(ec)) {
            TreeEntry e;
            e.path = fs::relative(it->path(), dir, ec).generic_string() + " -> " + fs::read_symlink(it->path(), ec).generic_string();
            out.push_back(e);
            continue;
        }
        if (!it->is_regular_file(ec)) continue;
        TreeEntry e;
        e.path = fs::relative(it->path(), dir, ec).generic_string();
        e.size = (uint64_t)it->file_size(ec);
        fileHash(it->path(), e.hash);
        out.push_back(std::move(e));
    }
    std::sort(out.begin(), out.end(), [](const TreeEntry& a, const TreeEntry& b) { return a.path < b.path; });
    return out;
}

std::string treeDifference(const std::vector<TreeEntry>& a, const std::vector<TreeEntry>& b) {
    size_t i = 0, j = 0;
    while (i < a.size() || j < b.size()) {
        if (j >= b.size() || (i < a.size() && a[i].path < b[j].path)) return a[i].path + " disappeared";
        if (i >= a.size() || b[j].path < a[i].path) return b[j].path + " appeared";
        if (a[i].size != b[j].size || a[i].hash != b[j].hash) return a[i].path + " changed";
        ++i, ++j;
    }
    return {};
}

std::string checkMachO(const std::vector<uint8_t>& bytes, const std::string& name, const OsVersion& minOs,
                       const std::vector<std::string>& archs) {
    if (!isMachO(bytes)) return "";
    std::vector<MachOSlice> slices;
    if (!machoMinOs(bytes, slices) || slices.empty()) return name + " carries no min OS (LC_BUILD_VERSION)";
    for (const auto& sl : slices) {
        OsVersion v;
        int cmp = 0;
        if (!parseOsVersion(sl.minOs, v) || !compareOsVersion(v, minOs, cmp))
            return name + " (" + sl.arch + ") has an unreadable min OS '" + sl.minOs + "'";
        if (cmp > 0)
            return name + " (" + sl.arch + ") needs " + sl.minOs + ", above the game's " + minOs.text() +
                   ": it was built for a newer OS than the game says it runs on";
    }
    for (const std::string& a : archs)
        if (std::none_of(slices.begin(), slices.end(), [&](const MachOSlice& sl) { return sl.arch == a; }))
            return name + " has no " + a + " slice";
    return "";
}

std::string checkGlibc(const std::vector<uint8_t>& bytes, const std::string& name, const OsVersion& floor,
                       std::string& found) {
    found.clear();
    if (!elfMaxGlibc(bytes, found) || found.empty()) return "";
    OsVersion v;
    int cmp = 0;
    if (!parseOsVersion("glibc-" + found, v) || !compareOsVersion(v, floor, cmp))
        return name + " names an unreadable glibc version '" + found + "'";
    if (cmp > 0)
        return name + " needs glibc " + found + ", above the target's " + floor.text() +
               ": it will not start on the systems the target names";
    return "";
}

Digest::Digest() : m_state(XXH64_createState()) { XXH64_reset((XXH64_state_t*)m_state, 0); }
Digest::~Digest() { XXH64_freeState((XXH64_state_t*)m_state); }
Digest& Digest::add(const void* data, size_t size) {
    XXH64_update((XXH64_state_t*)m_state, data, size);
    return *this;
}
uint64_t Digest::value() const { return XXH64_digest((const XXH64_state_t*)m_state); }
std::string Digest::hex() const {
    char b[17];
    std::snprintf(b, sizeof b, "%016llx", (unsigned long long)value());
    return b;
}

}  // namespace pkg
