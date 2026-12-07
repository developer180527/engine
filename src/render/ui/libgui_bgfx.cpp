#include "libgui_shader_blobs.h"   // first: it configures <bgfx/embedded_shader.h>
#include "libgui_bgfx.h"

#include <cstring>

namespace {

// libgui::mesh::Vertex, attribute by attribute, and where each one goes.
struct Expected { const char* name; uint32_t floats; bgfx::Attrib::Enum attrib; };
const Expected kVertex[] = {
    {"pos",          2, bgfx::Attrib::Position},
    {"local",        2, bgfx::Attrib::TexCoord0},
    {"uv",           2, bgfx::Attrib::TexCoord1},
    {"color",        4, bgfx::Attrib::Color0},
    {"border_color", 4, bgfx::Attrib::Color1},
    {"clip",         4, bgfx::Attrib::TexCoord2},
    {"params",       4, bgfx::Attrib::TexCoord3},
    {"half_size",    2, bgfx::Attrib::TexCoord4},
    {"seg",          4, bgfx::Attrib::TexCoord5},
};
constexpr uint32_t kAttribs = sizeof(kVertex) / sizeof(kVertex[0]);

constexpr uint64_t kPremultipliedBlend =
    BGFX_STATE_WRITE_RGB | BGFX_STATE_WRITE_A |
    BGFX_STATE_BLEND_FUNC_SEPARATE(BGFX_STATE_BLEND_ONE, BGFX_STATE_BLEND_INV_SRC_ALPHA,
                                   BGFX_STATE_BLEND_ONE, BGFX_STATE_BLEND_INV_SRC_ALPHA);

constexpr uint32_t kSampler = BGFX_SAMPLER_U_CLAMP | BGFX_SAMPLER_V_CLAMP;

}  // namespace

bool LibguiBgfx::checkContract(uint32_t libraryContract, std::string& error) {
    if (libraryContract == kShaderContract) return true;
    error = "libgui render contract " + std::to_string(libraryContract) +
            ", but the bgfx shaders (src/render/ui/shaders) are a port of contract " +
            std::to_string(kShaderContract) +
            ": port ui.wgsl's changes, then raise LibguiBgfx::kShaderContract";
    return false;
}

bool LibguiBgfx::checkLibrary(std::string& error) {
    if (libgui_abi_version() != LIBGUI_ABI_VERSION) {
        error = "libgui ABI " + std::to_string(libgui_abi_version()) +
                " does not match its header's " + std::to_string(LIBGUI_ABI_VERSION);
        return false;
    }
    if (!checkContract(libgui_contract_version(), error)) return false;
    if (libgui_vertex_attribute_count() != kAttribs) {
        error = "libgui's vertex has " + std::to_string(libgui_vertex_attribute_count()) +
                " attributes; the bgfx shaders read " + std::to_string(kAttribs);
        return false;
    }
    uint32_t offset = 0;
    for (uint32_t i = 0; i < kAttribs; ++i) {
        uint32_t floats = 0, at = 0;
        const char* name = libgui_vertex_attribute_name(i);
        if (!libgui_vertex_attribute(i, &floats, &at) || !name ||
            std::strcmp(name, kVertex[i].name) != 0 || floats != kVertex[i].floats ||
            at != offset) {
            error = std::string("libgui vertex attribute ") + std::to_string(i) + " is '" +
                    (name ? name : "?") + "' (" + std::to_string(floats) + " floats at " +
                    std::to_string(at) + "); the bgfx shaders expect '" + kVertex[i].name +
                    "' (" + std::to_string(kVertex[i].floats) + " at " + std::to_string(offset) + ")";
            return false;
        }
        offset += floats * 4;
    }
    if (offset != libgui_vertex_stride()) {
        error = "libgui vertex stride " + std::to_string(libgui_vertex_stride()) +
                " != " + std::to_string(offset) + " from its attributes";
        return false;
    }
    return true;
}

void LibguiBgfx::prepareUi(LibguiUi* ui) {
    destroyAtlas(m_atlases[ui]);   // a fresh, empty atlas for this Ui
    libgui_enable_mesh(ui, 1);
    // 16-bit indices, and a chunk well inside bgfx's transient vertex buffer
    // (6 MiB by default; a vertex is 112 bytes, so 16384 of them is 1.75 MiB).
    libgui_set_mesh_limits(ui, 16384, 0);
}

bool LibguiBgfx::init(std::string& error) {
    if (!checkLibrary(error)) return false;
    m_layout.begin();
    for (const Expected& e : kVertex)
        m_layout.add(e.attrib, (uint8_t)e.floats, bgfx::AttribType::Float);
    m_layout.end();

    const bgfx::RendererType::Enum type = bgfx::getRendererType();
    // Direct3D 12 takes DXIL, and Windows on ARM has none (shaderc cannot
    // make it there): D3D12 runs D3D11's DXBC too, as the engine's own
    // compiled-in program does (pipeline/shader_blobs.h). Without this, game
    // UI was not drawn on Windows on ARM (BUG-0246).
    auto shader = [type](const char* name) {
        bgfx::ShaderHandle h = bgfx::createEmbeddedShader(kLibguiShaders, type, name);
        if (!bgfx::isValid(h) && type == bgfx::RendererType::Direct3D12)
            h = bgfx::createEmbeddedShader(kLibguiShaders, bgfx::RendererType::Direct3D11, name);
        return h;
    };
    m_program = bgfx::createProgram(shader("vs_libgui"), shader("fs_libgui"), true);
    if (!bgfx::isValid(m_program)) {
        error = std::string("libgui shader program failed to create for renderer ") +
                bgfx::getRendererName(type);
        return false;
    }
    m_uGlobals = bgfx::createUniform("u_globals", bgfx::UniformType::Vec4);
    m_sTex     = bgfx::createUniform("s_tex", bgfx::UniformType::Sampler);
    return true;
}

void LibguiBgfx::shutdown() {
    auto kill = [](auto& h) { if (bgfx::isValid(h)) bgfx::destroy(h); h = BGFX_INVALID_HANDLE; };
    kill(m_program);
    kill(m_uGlobals);
    kill(m_sTex);
    for (auto& [ui, atlas] : m_atlases) destroyAtlas(atlas);
    m_atlases.clear();
    m_textures.clear();   // registered textures belong to the caller
}

uint64_t LibguiBgfx::registerTexture(bgfx::TextureHandle tex) {
    const uint64_t id = m_nextTexture++;
    m_textures[id] = tex;
    return id;
}

void LibguiBgfx::releaseUi(LibguiUi* ui) {
    auto it = m_atlases.find(ui);
    if (it == m_atlases.end()) return;
    destroyAtlas(it->second);
    m_atlases.erase(it);
}

void LibguiBgfx::destroyAtlas(Atlas& atlas) {
    for (AtlasPage& p : atlas)
        if (bgfx::isValid(p.tex)) bgfx::destroy(p.tex);
    atlas.clear();
}

namespace {
// A row of a page, hashed eight bytes at a time. Only compared with the same
// row's hash before, so it needs to change when the row does, not to be a
// good hash across rows.
uint64_t hashRow(const uint8_t* row, uint32_t bytes) {
    uint64_t h = 0x9e3779b97f4a7c15ull ^ bytes;
    uint32_t i = 0;
    for (; i + 8 <= bytes; i += 8) {
        uint64_t w;
        std::memcpy(&w, row + i, 8);
        h = (h ^ w) * 0xff51afd7ed558ccdull;
        h ^= h >> 32;
    }
    for (; i < bytes; ++i) h = (h ^ row[i]) * 0x100000001b3ull;
    return h;
}
}  // namespace

bool LibguiBgfx::changedRows(const uint8_t* page, uint32_t n, std::vector<uint64_t>& rowHash, uint32_t& first,
                             uint32_t& last) {
    if (rowHash.size() != n) rowHash.assign(n, 0);
    bool any = false;
    for (uint32_t y = 0; y < n; ++y) {
        const uint64_t h = hashRow(page + (size_t)y * n, n);
        if (h == rowHash[y]) continue;
        rowHash[y] = h;
        if (!any) first = y;
        last = y;
        any = true;
    }
    return any;
}

// One R8 texture per atlas page, updated when the page's version moves. A
// page of size 0 is a released slot: nothing draws from it.
//
// Only the rows that changed go up. libgui says THAT a page changed, not
// where, and a new glyph touches a few rows of 2048; sending the whole page
// cost a 4 MB copy, and on Metal bgfx blits an update through a temporary
// texture of the update's size, so each new glyph also made and freed a 4 MB
// GPU texture. The driver keeps freed memory as purgeable, and a game's
// first seconds of text added up to 68-140 MB of its footprint (measured
// 2026-12-08 on The Last Rotor). A new page goes up whole, once.
void LibguiBgfx::uploadAtlas(LibguiUi* ui, Atlas& atlas) {
    uint64_t count = 0;
    const LibguiAtlasPage* pages = libgui_frame_atlas_pages(ui, &count);
    if (!pages) return;
    if (atlas.size() < count) atlas.resize(count);
    for (uint64_t i = 0; i < count; ++i) {
        const LibguiAtlasPage& src = pages[i];
        AtlasPage& dst = atlas[i];
        if (!src.data || src.size == 0 || src.version == dst.version) continue;
        const uint32_t n = src.size;
        if (n != dst.size || !bgfx::isValid(dst.tex)) {
            if (bgfx::isValid(dst.tex)) bgfx::destroy(dst.tex);
            // Without data: bgfx makes a texture created with data immutable.
            dst.tex = bgfx::createTexture2D((uint16_t)n, (uint16_t)n, false, 1, bgfx::TextureFormat::R8, kSampler);
            bgfx::updateTexture2D(dst.tex, 0, 0, 0, 0, (uint16_t)n, (uint16_t)n, bgfx::copy(src.data, n * n));
            dst.size = n;
            uint32_t first = 0, last = 0;
            dst.rowHash.clear();
            changedRows(src.data, n, dst.rowHash, first, last);   // the hashes of what went up
            dst.version = src.version;
            continue;
        }
        uint32_t first = 0, last = 0;
        if (changedRows(src.data, n, dst.rowHash, first, last)) {
            const uint32_t rows = last - first + 1;
            bgfx::updateTexture2D(dst.tex, 0, 0, 0, (uint16_t)first, (uint16_t)n, (uint16_t)rows,
                                  bgfx::copy(src.data + (size_t)first * n, rows * n), (uint16_t)n);
        }
        dst.version = src.version;
    }
}

bool LibguiBgfx::render(LibguiUi* ui, bgfx::ViewId view, uint16_t fbWidth, uint16_t fbHeight,
                        Output output) {
    auto found = m_atlases.find(ui);
    if (found == m_atlases.end()) return false;
    Atlas& atlas = found->second;
    uploadAtlas(ui, atlas);

    LibguiGlobals g{};
    libgui_frame_globals(ui, &g);
    const float globals[4] = { g.screen_width, g.screen_height, g.scale,
                               output == Output::SrgbTexture ? 1.0f : 0.0f };

    bgfx::setViewRect(view, 0, 0, fbWidth, fbHeight);
    bgfx::setViewMode(view, bgfx::ViewMode::Sequential);   // UI order is paint order
    bgfx::touch(view);

    uint64_t vcount = 0, icount = 0, bcount = 0, ccount = 0;
    const uint8_t*         verts   = (const uint8_t*)libgui_mesh_vertices(ui, &vcount);
    const uint32_t*        indices = libgui_mesh_indices(ui, &icount);
    const LibguiBatch*     batches = libgui_mesh_batches(ui, &bcount);
    const LibguiMeshChunk* chunks  = libgui_mesh_chunks(ui, &ccount);
    if (!verts || !indices || !batches || !chunks) return true;   // an empty frame
    const uint32_t stride = m_layout.getStride();

    for (uint64_t c = 0; c < ccount; ++c) {
        const LibguiMeshChunk& ch = chunks[c];
        // A frame that built nothing still has a chunk, with no vertices; bgfx
        // asserts on a zero-sized transient buffer (BUG-0242).
        if (ch.vertex_count == 0 || ch.index_count == 0) continue;
        // prepareUi's limits keep a chunk inside a 16-bit index range; if
        // bgfx's transient budget still says no, the chunk is dropped rather
        // than drawn half.
        if (bgfx::getAvailTransientVertexBuffer(ch.vertex_count, m_layout) < ch.vertex_count ||
            bgfx::getAvailTransientIndexBuffer(ch.index_count) < ch.index_count)
            continue;
        bgfx::TransientVertexBuffer tvb;
        bgfx::TransientIndexBuffer  tib;
        bgfx::allocTransientVertexBuffer(&tvb, ch.vertex_count, m_layout);
        bgfx::allocTransientIndexBuffer(&tib, ch.index_count);
        std::memcpy(tvb.data, verts + (size_t)ch.vertex_first * stride,
                    (size_t)ch.vertex_count * stride);
        uint16_t* dst = (uint16_t*)tib.data;
        for (uint32_t i = 0; i < ch.index_count; ++i)
            dst[i] = (uint16_t)indices[ch.index_first + i];

        for (uint32_t b = 0; b < ch.batch_count; ++b) {
            const LibguiBatch& d = batches[ch.batch_first + b];
            bgfx::TextureHandle tex = BGFX_INVALID_HANDLE;
            if (d.texture_kind == 0) {
                if (d.texture_index < atlas.size()) tex = atlas[d.texture_index].tex;
            } else {
                auto it = m_textures.find(d.texture_index);
                if (it != m_textures.end()) tex = it->second;   // unknown: skip, don't guess
            }
            if (!bgfx::isValid(tex)) continue;
            bgfx::setVertexBuffer(0, &tvb);
            bgfx::setIndexBuffer(&tib, d.first, d.count);
            bgfx::setTexture(0, m_sTex, tex, kSampler);
            bgfx::setUniform(m_uGlobals, globals);
            bgfx::setState(kPremultipliedBlend);
            bgfx::submit(view, m_program);
        }
    }
    return true;
}
