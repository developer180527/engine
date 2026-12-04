// file_names — names Windows gives a meaning of its own (WO-117).
//
// A name that arrives from outside (a shared cache's manifest, a script) and
// becomes a file name has to be refused, on every platform, if Windows would
// open something else for it. Shared by the DDC manifest and the engine's
// script paths (src/runtime/scripting/script_paths.h), so the two agree.
#pragma once

#include <cctype>
#include <string>
#include <string_view>

namespace assetlib {

// Windows opens a device for these names in any folder, with any extension:
// CON, PRN, AUX, NUL, CONIN$, CONOUT$, COM0-9 and LPT0-9, and COM and LPT
// with a superscript 1, 2 or 3. Spaces and dots before the extension do not
// change that ("nul .txt" is NUL).
inline bool isWindowsDeviceName(std::string_view part) {
    std::string stem(part.substr(0, part.find('.')));
    while (!stem.empty() && (stem.back() == ' ' || stem.back() == '.')) stem.pop_back();
    for (char& c : stem) c = (char)std::toupper((unsigned char)c);
    if (stem == "CON" || stem == "PRN" || stem == "AUX" || stem == "NUL" || stem == "CONIN$" || stem == "CONOUT$")
        return true;
    const bool comOrLpt = stem.rfind("COM", 0) == 0 || stem.rfind("LPT", 0) == 0;
    if (comOrLpt && stem.size() == 4) return stem[3] >= '0' && stem[3] <= '9';
    // ¹ ² ³ in UTF-8: C2 B9, C2 B2, C2 B3.
    return comOrLpt && stem.size() == 5 && (unsigned char)stem[3] == 0xC2 &&
           ((unsigned char)stem[4] == 0xB9 || (unsigned char)stem[4] == 0xB2 || (unsigned char)stem[4] == 0xB3);
}

// Windows drops a trailing dot or space from a file name, so "a.ctex." and
// "a.ctex " are second names for "a.ctex".
inline bool windowsDropsTheEnd(std::string_view name) {
    return !name.empty() && (name.back() == '.' || name.back() == ' ');
}

}  // namespace assetlib
