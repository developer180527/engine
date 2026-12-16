#include "core/content/content_mount.h"

#include <algorithm>
#include <fstream>
#include <set>

#include <assetlib/file_io.h>

#include "core/content/pack_reader.h"

namespace fs = std::filesystem;

namespace content {

Mount::Mount() = default;
Mount::~Mount() = default;

Mount& mount() {
    static Mount m;
    return m;
}

static int g_holds = 0;   // MountHolds that hold mount()

MountHold::MountHold() { mount(); }   // made first, so it outlives this one

bool MountHold::take(const fs::path& root, std::string& why) {
    std::error_code ec;
    if (g_holds == 0 || mount().root() != fs::absolute(root, ec).lexically_normal())
        if (!mount().mountRoot(root, why)) return false;
    if (!m_held) { m_held = true; ++g_holds; }
    return true;
}

void MountHold::release() {
    if (!m_held) return;
    m_held = false;
    if (--g_holds == 0) mount().clear();
}

void Mount::clear() {
    m_index.clear();
    m_packs.clear();
    m_root.clear();
}

bool Mount::mountRoot(const fs::path& root, std::string& why) {
    clear();
    std::error_code ec;
    m_root = fs::absolute(root, ec).lexically_normal();
    std::vector<fs::path> files;
    for (const auto& e : fs::directory_iterator(m_root / kPackDir, ec))
        if (e.path().extension() == kPackExt) files.push_back(e.path());
    std::sort(files.begin(), files.end());
    for (const fs::path& f : files) {
        auto p = std::make_unique<PackReader>();
        if (!p->open(f, why)) { clear(); return false; }
        for (size_t i = 0; i < p->size(); ++i) {
            const std::string key(p->path(i));
            if (!m_index.emplace(key, Ref{p.get(), i}).second) {
                why = f.string() + ": '" + key + "' is in another pack too";
                clear();
                return false;
            }
        }
        m_packs.push_back(std::move(p));
    }
    return true;
}

bool Mount::keyOf(const fs::path& p, std::string& key) const {
    if (m_root.empty() || m_packs.empty()) return false;
    std::error_code ec;
    const fs::path abs = p.is_absolute() ? p.lexically_normal() : fs::absolute(p, ec).lexically_normal();
    const fs::path rel = abs.lexically_relative(m_root);
    if (rel.empty() || *rel.begin() == "..") return false;
    key = rel.generic_string();
    return key != ".";
}

const Mount::Ref* Mount::findKey(const std::string& key) const {
    const auto it = m_index.find(key);
    return it == m_index.end() ? nullptr : &it->second;
}

bool Mount::read(const fs::path& p, std::vector<uint8_t>& out, std::string* why) const {
    std::string key, w;
    if (keyOf(p, key))
        if (const Ref* r = findKey(key)) {
            if (r->pack->read(r->index, out, w)) return true;
            if (why) *why = w;
            return false;
        }
    std::ifstream f(p, std::ios::binary);
    if (!f) { if (why) *why = p.string() + ": not found"; return false; }
    f.seekg(0, std::ios::end);
    const std::streamoff n = f.tellg();
    if (n < 0) { if (why) *why = p.string() + ": cannot be read"; return false; }
    f.seekg(0);
    out.resize((size_t)n);
    if (n && !f.read(reinterpret_cast<char*>(out.data()), n)) {
        if (why) *why = p.string() + ": cannot be read";
        out.clear();
        return false;
    }
    return true;
}

bool Mount::readText(const fs::path& p, std::string& out, std::string* why) const {
    std::vector<uint8_t> b;
    if (!read(p, b, why)) return false;
    out.assign(b.begin(), b.end());
    return true;
}

bool Mount::exists(const fs::path& p) const {
    std::string key;
    if (keyOf(p, key) && findKey(key)) return true;
    std::error_code ec;
    return fs::is_regular_file(p, ec);
}

std::vector<fs::path> Mount::list(const fs::path& dir, std::string_view ext) const {
    std::set<fs::path> out;
    std::string key;
    if (keyOf(dir, key)) {
        const std::string prefix = key + "/";
        for (const auto& [k, r] : m_index) {
            if (k.compare(0, prefix.size(), prefix) != 0 || k.find('/', prefix.size()) != std::string::npos) continue;
            const fs::path f = m_root / fs::path(k);
            if (ext.empty() || f.extension() == ext) out.insert(f);
        }
    }
    std::error_code ec;
    for (const auto& e : fs::directory_iterator(dir, ec))
        if (e.is_regular_file(ec) && (ext.empty() || e.path().extension() == ext)) out.insert(e.path());
    return {out.begin(), out.end()};
}

bool Mount::locate(const fs::path& p, Located& out) const {
    out = {};
    std::string key;
    if (keyOf(p, key))
        if (const Ref* r = findKey(key)) {
            if (r->pack->entry(r->index).codec != pack::Raw) return false;
            out.pack = r->pack;
            out.index = r->index;
            out.size = r->pack->entry(r->index).rawSize;
            return true;
        }
    std::error_code ec;
    if (!fs::is_regular_file(p, ec)) return false;
    out.disk = p;
    out.size = (uint64_t)fs::file_size(p, ec);
    return !ec;
}

int64_t Mount::readRange(const Located& at, uint64_t offset, void* dst, uint64_t count) const {
    if (at.pack) return at.pack->readRange(at.index, offset, dst, count);
    return -1;   // a loose file: the caller streams it from disk as before
}

void installAssetlibReader() {
    assetlib::setFileReader([](const fs::path& p, std::vector<uint8_t>& out) { return mount().read(p, out); });
}

}  // namespace content
