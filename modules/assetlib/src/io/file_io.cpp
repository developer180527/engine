#include "assetlib/file_io.h"

#include <atomic>
#include <fstream>

namespace assetlib {

namespace {
std::atomic<FileReader> g_reader{nullptr};
}

void setFileReader(FileReader reader) { g_reader.store(reader, std::memory_order_release); }

bool readFileFromDisk(const std::filesystem::path& path, std::vector<uint8_t>& out) {
    out.clear();
    std::ifstream f(path, std::ios::binary);
    if (!f) return false;
    f.seekg(0, std::ios::end);
    const std::streamoff n = f.tellg();
    if (n < 0) return false;
    f.seekg(0);
    out.resize((size_t)n);
    if (n && !f.read(reinterpret_cast<char*>(out.data()), n)) { out.clear(); return false; }
    return true;
}

bool readFile(const std::filesystem::path& path, std::vector<uint8_t>& out) {
    if (const FileReader r = g_reader.load(std::memory_order_acquire)) return r(path, out);
    return readFileFromDisk(path, out);
}

}  // namespace assetlib
