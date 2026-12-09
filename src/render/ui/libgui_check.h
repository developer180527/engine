#pragma once
// libgui_check — what every renderer's port of libgui's shader was made for,
// and the check that the linked libgui is still that (WO-067, WO-148).
//
// The port, shaders/libgui_ui.slang, drawn by bgfx ({vs,fs}_libgui.slang,
// libgui_bgfx.cpp) and by wgpu (libgui.slang, wgpu/wgpu_ui.cpp), reads
// libgui's mesh vertex at one
// render contract version, kShaderContract. Each renderer's init refuses a
// library whose libgui_contract_version() differs, or whose vertex layout is
// not the one below: a pre-1.0 change stops there, by name, instead of
// drawing a nearly-right frame. No graphics API here: both include it.
#include <libgui.h>

#include <cstdint>
#include <cstring>
#include <string>

namespace libguicheck {

// The libgui render contract the shaders were ported from.
inline constexpr uint32_t kShaderContract = 5;

// libgui::mesh::Vertex, attribute by attribute, in order: each renderer maps
// attribute i to its own input i.
struct Attribute { const char* name; uint32_t floats; };
inline constexpr Attribute kVertex[] = {
    {"pos", 2}, {"local", 2}, {"uv", 2}, {"color", 4}, {"border_color", 4},
    {"clip", 4}, {"params", 4}, {"half_size", 2}, {"seg", 4},
};
inline constexpr uint32_t kAttributes = sizeof(kVertex) / sizeof(kVertex[0]);

// Contract version alone, for a given number (a test feeds a wrong one).
inline bool checkContract(uint32_t libraryContract, std::string& error) {
    if (libraryContract == kShaderContract) return true;
    error = "libgui render contract " + std::to_string(libraryContract) +
            ", but the renderers' ports of ui.wgsl (src/render/ui/shaders) are of contract " +
            std::to_string(kShaderContract) +
            ": port ui.wgsl's changes to both, then raise libguicheck::kShaderContract";
    return false;
}

// ABI, contract version and vertex layout, against the linked library. False
// with `error` naming what disagrees. Needs no GPU.
inline bool checkLibrary(std::string& error) {
    if (libgui_abi_version() != LIBGUI_ABI_VERSION) {
        error = "libgui ABI " + std::to_string(libgui_abi_version()) + " does not match its header's " +
                std::to_string(LIBGUI_ABI_VERSION);
        return false;
    }
    if (!checkContract(libgui_contract_version(), error)) return false;
    if (libgui_vertex_attribute_count() != kAttributes) {
        error = "libgui's vertex has " + std::to_string(libgui_vertex_attribute_count()) +
                " attributes; the shaders read " + std::to_string(kAttributes);
        return false;
    }
    uint32_t offset = 0;
    for (uint32_t i = 0; i < kAttributes; ++i) {
        uint32_t floats = 0, at = 0;
        const char* name = libgui_vertex_attribute_name(i);
        if (!libgui_vertex_attribute(i, &floats, &at) || !name || std::strcmp(name, kVertex[i].name) != 0 ||
            floats != kVertex[i].floats || at != offset) {
            error = std::string("libgui vertex attribute ") + std::to_string(i) + " is '" + (name ? name : "?") +
                    "' (" + std::to_string(floats) + " floats at " + std::to_string(at) +
                    "); the shaders expect '" + kVertex[i].name + "' (" + std::to_string(kVertex[i].floats) +
                    " at " + std::to_string(offset) + ")";
            return false;
        }
        offset += floats * 4;
    }
    if (offset != libgui_vertex_stride()) {
        error = "libgui vertex stride " + std::to_string(libgui_vertex_stride()) + " != " + std::to_string(offset) +
                " from its attributes";
        return false;
    }
    return true;
}

}  // namespace libguicheck
