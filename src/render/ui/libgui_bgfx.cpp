#include "libgui_shader_blobs.h"
#include "libgui_bgfx.h"

#include <cstring>

namespace {

// Where each of libgui's vertex attributes (libgui_check.h's table, in order)
// goes in bgfx's layout.
constexpr bgfx::Attrib::Enum kAttrib[] = {
    bgfx::Attrib::Position, bgfx::Attrib::TexCoord0, bgfx::Attrib::TexCoord1, bgfx::Attrib::Color0,
    bgfx::Attrib::Color1, bgfx::Attrib::TexCoord2, bgfx::Attrib::TexCoord3, bgfx::Attrib::TexCoord4,
    bgfx::Attrib::TexCoord5,
};
static_assert(sizeof(kAttrib) / sizeof(kAttrib[0]) == libguicheck::kAttributes);

constexpr uint64_t kPremultipliedBlend =
    BGFX_STATE_WRITE_RGB | BGFX_STATE_WRITE_A |
    BGFX_STATE_BLEND_FUNC_SEPARATE(BGFX_STATE_BLEND_ONE, BGFX_STATE_BLEND_INV_SRC_ALPHA,
                                   BGFX_STATE_BLEND_ONE, BGFX_STATE_BLEND_INV_SRC_ALPHA);

constexpr uint32_t kSampler = BGFX_SAMPLER_U_CLAMP | BGFX_SAMPLER_V_CLAMP;

}  // namespace

void LibguiBgfx::prepareUi(LibguiUi* ui) {
    destroyAtlas(m_atlases[ui]);   // a fresh, empty atlas for this Ui
    libgui_enable_mesh(ui, 1);
    // 16-bit indices, and a chunk well inside bgfx's transient vertex buffer
    // (6 MiB by default; a vertex is 112 bytes, so 16384 of them is 1.75 MiB).
    libgui_set_mesh_limits(ui, 16384, 0);
}

bool LibguiBgfx::init(std::string& error) {
    if (!libguicheck::checkLibrary(error)) return false;
    m_layout.begin();
    for (uint32_t i = 0; i < libguicheck::kAttributes; ++i)
        m_layout.add(kAttrib[i], (uint8_t)libguicheck::kVertex[i].floats, bgfx::AttribType::Float);
    m_layout.end();

    const bgfx::RendererType::Enum type = bgfx::getRendererType();
    m_program = bgfx::createProgram(libguiVertexShader(), libguiFragmentShader(), true);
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

// One R8 texture per atlas page, made again, with the page's pixels, each
// time the page's version moves. A page of size 0 is a released slot:
// nothing draws from it.
//
// Made again rather than updated. On Metal a texture like this one is
// Managed, and bgfx::updateTexture2D copies into it through a temporary
// texture and a GPU blit; after even one such update the driver held about
// 68 MB more, which it kept purging and taking back every few seconds (The
// Last Rotor, 2026-12-08: steady 130 MB of graphics memory without it, 130 to
// 198 MB with it, the same with one full upload as with many). A texture
// created with its pixels has them written on the CPU and no blit. A page
// changes as glyphs are added, a few dozen times while a game's text first
// appears and rarely after, so the cost is a 4 MB copy now and then. The new
// texture is made before the old one goes, so the handle always changes.
void LibguiBgfx::uploadAtlas(const Frame& frame, Atlas& atlas) {
    const LibguiAtlasPage* pages = frame.pages;
    const uint64_t count = frame.pageCount;
    if (!pages) return;
    if (atlas.size() < count) atlas.resize(count);
    for (uint64_t i = 0; i < count; ++i) {
        const LibguiAtlasPage& src = pages[i];
        AtlasPage& dst = atlas[i];
        if (!src.data || src.size == 0 || src.version == dst.version) continue;
        ++m_pageUploads;
        const bgfx::TextureHandle old = dst.tex;
        dst.tex = bgfx::createTexture2D((uint16_t)src.size, (uint16_t)src.size, false, 1, bgfx::TextureFormat::R8,
                                        kSampler, bgfx::copy(src.data, src.size * src.size));
        if (bgfx::isValid(old)) bgfx::destroy(old);
        dst.size = src.size;
        dst.version = src.version;
    }
}

LibguiBgfx::Frame LibguiBgfx::frameOf(LibguiUi* ui) {
    Frame f;
    LibguiGlobals g{};
    libgui_frame_globals(ui, &g);
    f.width = g.screen_width;
    f.height = g.screen_height;
    f.scale = g.scale;
    f.vertices = (const uint8_t*)libgui_mesh_vertices(ui, &f.vertexCount);
    f.indices = libgui_mesh_indices(ui, &f.indexCount);
    f.batches = libgui_mesh_batches(ui, &f.batchCount);
    f.chunks = libgui_mesh_chunks(ui, &f.chunkCount);
    f.pages = libgui_frame_atlas_pages(ui, &f.pageCount);
    return f;
}

bool LibguiBgfx::render(LibguiUi* ui, bgfx::ViewId view, uint16_t fbWidth, uint16_t fbHeight,
                        Output output) {
    if (m_atlases.find(ui) == m_atlases.end()) return false;
    render(ui, frameOf(ui), view, fbWidth, fbHeight, output);
    return true;
}

void LibguiBgfx::releaseKey(const void* key) {
    auto it = m_atlases.find(key);
    if (it == m_atlases.end()) return;
    destroyAtlas(it->second);
    m_atlases.erase(it);
}

void LibguiBgfx::render(const void* key, const Frame& frame, bgfx::ViewId view, uint16_t fbWidth,
                        uint16_t fbHeight, Output output) {
    Prepared p;
    prepare(key, frame, p);
    submit(p, view, fbWidth, fbHeight, output);
}

void LibguiBgfx::prepare(const void* key, const Frame& frame, Prepared& out) {
    out = Prepared{};
    out.width = frame.width;
    out.height = frame.height;
    out.scale = frame.scale;
    Atlas& atlas = m_atlases[key];
    uploadAtlas(frame, atlas);

    const uint8_t*         verts   = frame.vertices;
    const uint32_t*        indices = frame.indices;
    const LibguiBatch*     batches = frame.batches;
    const LibguiMeshChunk* chunks  = frame.chunks;
    if (!verts || !indices || !batches || !chunks) return;   // an empty frame
    const uint32_t stride = m_layout.getStride();

    for (uint64_t c = 0; c < frame.chunkCount; ++c) {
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
        const uint32_t at = (uint32_t)out.vertices.size();
        out.vertices.push_back(tvb);
        out.indices.push_back(tib);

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
            out.draws.push_back({at, d.first, d.count, tex, d.texture_kind == 0 ? 0 : d.texture_index});
        }
    }
}

void LibguiBgfx::submit(const Prepared& p, bgfx::ViewId view, uint16_t fbWidth, uint16_t fbHeight, Output output) {
    const float globals[4] = { p.width, p.height, p.scale, output == Output::SrgbTexture ? 1.0f : 0.0f };
    bgfx::setViewRect(view, 0, 0, fbWidth, fbHeight);
    bgfx::setViewMode(view, bgfx::ViewMode::Sequential);   // UI order is paint order
    bgfx::touch(view);
    for (const Prepared::Draw& d : p.draws) {
        bgfx::setVertexBuffer(0, &p.vertices[d.chunk]);
        bgfx::setIndexBuffer(&p.indices[d.chunk], d.first, d.count);
        bgfx::setTexture(0, m_sTex, d.tex, kSampler);
        bgfx::setUniform(m_uGlobals, globals);
        bgfx::setState(kPremultipliedBlend);
        bgfx::submit(view, m_program);
    }
}
