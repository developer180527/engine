// utf8 — whether text is UTF-8 (WO-110).
//
// Every string the C API takes is UTF-8 (include/eng/eng_base.h), and one that
// is not is refused at the call, by name, instead of being stored and broken
// later: a name that cannot be saved, a title the OS shows as boxes, a path a
// file system reads as another file. Strict, as RFC 3629 has it: no overlong
// form (C0 AF for '/'), no surrogate (U+D800..DFFF), nothing past U+10FFFF,
// and no sequence cut short.
#pragma once

#include <cstddef>
#include <cstdint>
#include <string_view>

namespace utf8 {

constexpr size_t npos = std::string_view::npos;

// The offset of the first byte that is not where UTF-8 allows it; npos if all are.
inline size_t firstBad(std::string_view s) {
    const auto* p = reinterpret_cast<const uint8_t*>(s.data());
    const size_t n = s.size();
    size_t i = 0;
    while (i < n) {
        const uint8_t c = p[i];
        if (c < 0x80) { ++i; continue; }
        size_t len;
        uint8_t lo = 0x80, hi = 0xBF;   // the second byte's range
        if (c >= 0xC2 && c <= 0xDF)      len = 2;
        else if (c == 0xE0)              { len = 3; lo = 0xA0; }   // not overlong
        else if (c == 0xED)              { len = 3; hi = 0x9F; }   // not a surrogate
        else if (c >= 0xE1 && c <= 0xEF) len = 3;
        else if (c == 0xF0)              { len = 4; lo = 0x90; }   // not overlong
        else if (c == 0xF4)              { len = 4; hi = 0x8F; }   // not past U+10FFFF
        else if (c >= 0xF1 && c <= 0xF3) len = 4;
        else return i;                   // 80..C1, F5..FF: never a first byte
        if (i + 1 >= n || p[i + 1] < lo || p[i + 1] > hi) return i;
        for (size_t k = 2; k < len; ++k)
            if (i + k >= n || (p[i + k] & 0xC0) != 0x80) return i;
        i += len;
    }
    return npos;
}

inline bool valid(std::string_view s) { return firstBad(s) == npos; }

}  // namespace utf8
