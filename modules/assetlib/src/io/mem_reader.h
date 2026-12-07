#pragma once
// A bounds-checked cursor over a file read whole (assetlib/file_io.h): the
// readers' replacement for an ifstream or a FILE*, so a short file is a
// refused read and never a read past the buffer.
#include <cstdint>
#include <cstring>
#include <ios>
#include <string>
#include <vector>

namespace assetlib {

struct MemReader {
    const std::vector<uint8_t>& bytes;
    size_t pos = 0;

    size_t remaining() const { return bytes.size() - pos; }
    bool read(void* dst, size_t n) {
        if (n > remaining()) return false;
        if (n) std::memcpy(dst, bytes.data() + pos, n);
        pos += n;
        return true;
    }
    bool skip(size_t n) {
        if (n > remaining()) return false;
        pos += n;
        return true;
    }
    template <class T> bool pod(T& v) { return read(&v, sizeof v); }
};

}  // namespace assetlib

namespace assetlib {

// The same cursor with an istream's read/bool shape, for readers written
// against std::ifstream: `f.read(p, n)` then `if (!f)`. A read past the end
// reads nothing and leaves the stream failed, as an ifstream's would.
struct MemStream {
    const std::vector<uint8_t>& bytes;
    size_t pos = 0;
    bool failed = false;

    MemStream& read(char* dst, std::streamsize n) {
        if (failed || n < 0 || (size_t)n > bytes.size() - pos) { failed = true; return *this; }
        if (n) std::memcpy(dst, bytes.data() + pos, (size_t)n);
        pos += (size_t)n;
        return *this;
    }
    bool good() const { return !failed; }
    explicit operator bool() const { return !failed; }
    bool operator!() const { return failed; }
};

}  // namespace assetlib
