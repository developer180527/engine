// librhi_ui — the librhi renderer draws libgui's frames (WO-153): librhi_ui.h.
#include "render/librhi/librhi_ui.h"

#if ENGINE_WITH_GAME_UI
#include "core/logger.h"
#include "render/ui/libgui_check.h"

#include <libgui.h>

#include <cstring>

namespace librhiui {
namespace {

// render/ui/shaders/libgui_librhi.slang compiled to a metallib as the engine
// builds: `kLibguiMetallib`, `kLibguiMetallib_size`.
#include "librhi/libgui_metallib.h"

template <class T> T desc() {
    T d{};
    d.struct_size = uint32_t(sizeof(T));
    return d;
}

bool valid(RhiTexture t) { return t.generation != 0; }
bool valid(RhiBuffer b) { return b.generation != 0; }
bool valid(RhiSampler s) { return s.generation != 0; }

// The shader pulls a vertex as 14 float2s: libgui's 28 floats.
constexpr uint32_t kVertexBytes = 28 * 4;

uint32_t bits(float f) {
    uint32_t u;
    std::memcpy(&u, &f, 4);
    return u;
}

}  // namespace

bool UiPass::init(RhiDevice* device, std::string& error) {
    if (!libguicheck::checkLibrary(error)) return false;
    if (libgui_vertex_stride() != kVertexBytes) {
        error = "libgui's vertex is " + std::to_string(libgui_vertex_stride()) + " bytes; libgui_librhi.slang pulls "
                + std::to_string(kVertexBytes);
        return false;
    }
    m_device = device;
    m_stride = kVertexBytes;
    // libgui's contract: bilinear, clamped to the edge.
    RhiSamplerDesc sd = desc<RhiSamplerDesc>();
    sd.min_mag = RHI_FILTER_LINEAR;
    sd.mip = RHI_FILTER_LINEAR;
    sd.address = RHI_ADDRESS_CLAMP;
    if (rhiCreateSampler(device, &sd, &m_sampler) != RHI_SUCCESS) {
        error = std::string("the UI sampler could not be made: ") + rhiGetLastErrorMessage();
        m_device = nullptr;
        m_sampler = {};
        return false;
    }
    return true;
}

void UiPass::shutdown() {
    if (!m_device) return;
    for (auto& [ui, atlas] : m_atlases) destroyAtlas(atlas);
    m_atlases.clear();
    m_textures.clear();   // registered textures are the caller's
    for (auto& [f, p] : m_pipelines) rhiDestroyPipeline(m_device, p);
    m_pipelines.clear();
    for (Set& s : m_sets) {
        for (Slot& slot : s.slots) {
            releaseBuffer(slot.vertices);
            releaseBuffer(slot.indices);
        }
        s.slots.clear();
        for (RhiBuffer b : s.staging) rhiDestroyBuffer(m_device, b);
        s.staging.clear();
        s.done = 0;
    }
    if (valid(m_sampler)) rhiDestroySampler(m_device, m_sampler);
    m_sampler = {};
    m_device = nullptr;
}

void UiPass::prepareUi(LibguiUi* ui) {
    destroyAtlas(m_atlases[ui]);   // a fresh, empty atlas for this Ui
    libgui_enable_mesh(ui, 1);     // 32-bit indices: libgui's default chunk limit stands
}

void UiPass::releaseUi(LibguiUi* ui) {
    auto it = m_atlases.find(ui);
    if (it == m_atlases.end()) return;
    destroyAtlas(it->second);
    m_atlases.erase(it);
}

uint64_t UiPass::registerTexture(RhiTexture texture) {
    const uint64_t id = m_nextTexture++;
    m_textures[id] = texture;
    return id;
}

void UiPass::releaseTexture(uint64_t id) { m_textures.erase(id); }

// librhi destroys a texture once the GPU is done with the frames that used it.
void UiPass::destroyAtlas(Atlas& atlas) {
    for (AtlasPage& p : atlas)
        if (valid(p.texture)) rhiDestroyTexture(m_device, p.texture);
    atlas.clear();
}

void UiPass::releaseBuffer(Buffer& b) {
    if (valid(b.buffer)) rhiDestroyBuffer(m_device, b.buffer);
    b = {};
}

// Grown to the next power of two past `bytes`, its old self destroyed (librhi
// defers that until the GPU is done with it), never shrunk.
bool UiPass::write(Buffer& b, const void* data, uint64_t bytes, uint32_t usage, const char* label) {
    if (bytes > b.capacity) {
        releaseBuffer(b);
        uint64_t cap = 4096;
        while (cap < bytes) cap *= 2;
        RhiBufferDesc bd = desc<RhiBufferDesc>();
        bd.usage = usage;
        bd.size = cap;
        bd.memory = RHI_MEMORY_UPLOAD;
        bd.debug_name = label;
        if (rhiCreateBuffer(m_device, &bd, &b.buffer) != RHI_SUCCESS) {
            LOG_ERROR("Renderer", "forward-librhi: %s (%llu bytes) could not be made: %s", label,
                      static_cast<unsigned long long>(cap), rhiGetLastErrorMessage());
            b = {};
            return false;
        }
        b.capacity = cap;
        b.mapped = rhiMapBuffer(m_device, b.buffer);
        if (!b.mapped) { releaseBuffer(b); return false; }
    }
    std::memcpy(b.mapped, data, size_t(bytes));
    rhiFlushBuffer(m_device, b.buffer, 0, bytes);
    return true;
}

// One R8 texture per atlas page, written again each time the page's version
// moves (a page's version counts the glyphs added to that Ui's atlas, so two
// Uis reach the same version with different pixels: atlases are per Ui), and
// made again only when its size changes. The copy is recorded in the frame's
// list, from a staging buffer released once the list is submitted. A page of
// size 0 is a released slot: nothing draws from it.
void UiPass::uploadAtlas(RhiCommandList* cl, LibguiUi* ui, Atlas& atlas) {
    uint64_t count = 0;
    const LibguiAtlasPage* pages = libgui_frame_atlas_pages(ui, &count);
    if (!pages) return;
    if (atlas.size() < count) atlas.resize(count);
    for (uint64_t i = 0; i < count; ++i) {
        const LibguiAtlasPage& src = pages[i];
        AtlasPage& dst = atlas[i];
        if (!src.data || src.size == 0 || src.version == dst.version) continue;
        if (dst.size != src.size) {
            if (valid(dst.texture)) rhiDestroyTexture(m_device, dst.texture);
            dst = {};
            RhiTextureDesc td = desc<RhiTextureDesc>();
            td.dimension = RHI_TEXTURE_2D;
            td.format = RHI_FORMAT_R8_UNORM;
            td.width = td.height = src.size;
            td.usage = RHI_TEXTURE_USAGE_SAMPLED | RHI_TEXTURE_USAGE_COPY_DST;
            td.debug_name = "forward-librhi libgui atlas";
            if (rhiCreateTexture(m_device, &td, &dst.texture) != RHI_SUCCESS) {
                LOG_ERROR("Renderer", "forward-librhi: a %ux%u UI atlas page could not be made: %s", src.size,
                          src.size, rhiGetLastErrorMessage());
                dst = {};
                continue;
            }
            dst.size = src.size;
        }
        const uint32_t pitch = (src.size + 255u) & ~255u;
        RhiBufferDesc bd = desc<RhiBufferDesc>();
        bd.usage = RHI_BUFFER_USAGE_COPY_SRC;
        bd.size = uint64_t(pitch) * src.size;
        bd.memory = RHI_MEMORY_UPLOAD;
        bd.debug_name = "forward-librhi libgui atlas upload";
        RhiBuffer stage{};
        auto* mapped = rhiCreateBuffer(m_device, &bd, &stage) == RHI_SUCCESS
                           ? static_cast<uint8_t*>(rhiMapBuffer(m_device, stage)) : nullptr;
        if (!mapped) {
            LOG_ERROR("Renderer", "forward-librhi: a UI atlas page could not be uploaded: %s", rhiGetLastErrorMessage());
            if (valid(stage)) rhiDestroyBuffer(m_device, stage);
            continue;
        }
        for (uint32_t y = 0; y < src.size; ++y)
            std::memcpy(mapped + uint64_t(y) * pitch, src.data + uint64_t(y) * src.size, src.size);
        rhiFlushBuffer(m_device, stage, 0, bd.size);
        RhiTransition t{};
        t.texture = dst.texture;
        t.layout = RHI_LAYOUT_COPY_DST;
        t.discard = 1;   // the whole page is written
        rhiCmdTransition(cl, &t, 1);
        rhiCmdCopyBufferToTexture(cl, dst.texture, nullptr, stage, 0, pitch);
        t.layout = RHI_LAYOUT_SHADER_READ;
        t.discard = 0;
        rhiCmdTransition(cl, &t, 1);
        m_sets[m_set].staging.push_back(stage);
        dst.version = src.version;
        ++m_atlasUploads;
    }
}

RhiPipeline UiPass::pipelineFor(RhiFormat format) {
    auto it = m_pipelines.find(uint32_t(format));
    if (it != m_pipelines.end()) return it->second;
    RhiGraphicsPipelineDesc pd = desc<RhiGraphicsPipelineDesc>();
    pd.vertex = {kLibguiMetallib, size_t(kLibguiMetallib_size), "vsMain", {0, 0}};
    pd.fragment = {kLibguiMetallib, size_t(kLibguiMetallib_size), "fsMain", {0, 0}};
    pd.color_formats[0] = format;
    pd.color_count = 1;
    pd.cull = RHI_CULL_NONE;   // libgui's triangles come in either winding
    // Premultiplied: the shader's output is.
    pd.per_target_blend = 1;
    pd.targets[0].enable = 1;
    pd.targets[0].src_color = pd.targets[0].src_alpha = RHI_BLEND_FACTOR_ONE;
    pd.targets[0].dst_color = pd.targets[0].dst_alpha = RHI_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
    pd.targets[0].color_op = pd.targets[0].alpha_op = RHI_BLEND_OP_ADD;
    pd.debug_name = "forward-librhi libgui";
    RhiPipeline p{};
    if (rhiCreateGraphicsPipeline(m_device, &pd, &p) != RHI_SUCCESS) {
        LOG_ERROR("Renderer", "forward-librhi: the UI pipeline was refused: %s", rhiGetLastErrorMessage());
        return RhiPipeline{};
    }
    m_pipelines[uint32_t(format)] = p;
    return p;
}

void UiPass::beginFrame() {
    m_cursor = 0;
    if (!m_device) return;
    m_set = (m_set + 1) % kSets;
    Set& s = m_sets[m_set];
    if (s.done) rhiWait(m_device, RHI_QUEUE_GRAPHICS, s.done);
    s.done = 0;
}

void UiPass::submitted(RhiTimelineValue done) {
    Set& s = m_sets[m_set];
    s.done = done;
    // librhi keeps each alive until the copy recorded with it has run.
    for (RhiBuffer b : s.staging) rhiDestroyBuffer(m_device, b);
    s.staging.clear();
}

bool UiPass::encode(RhiCommandList* cl, LibguiUi* ui, RhiTexture target, RhiFormat format, uint32_t w, uint32_t h,
                    const float* clear, Output output) {
    m_lastDraws = 0;
    auto found = m_atlases.find(ui);
    if (found == m_atlases.end() || !m_device || !cl || !valid(target) || !w || !h) return false;
    Atlas& atlas = found->second;
    uploadAtlas(cl, ui, atlas);
    const RhiPipeline pipeline = pipelineFor(format);
    if (!pipeline.generation) return false;

    Set& set = m_sets[m_set];
    if (m_cursor >= set.slots.size()) set.slots.resize(m_cursor + 1);
    Slot& slot = set.slots[m_cursor++];

    uint64_t vcount = 0, icount = 0, bcount = 0, ccount = 0;
    const void* verts = libgui_mesh_vertices(ui, &vcount);
    const uint32_t* indices = libgui_mesh_indices(ui, &icount);
    const LibguiBatch* batches = libgui_mesh_batches(ui, &bcount);
    const LibguiMeshChunk* chunks = libgui_mesh_chunks(ui, &ccount);
    const bool drawable = verts && indices && batches && chunks && vcount && icount;
    if (drawable &&
        (!write(slot.vertices, verts, vcount * m_stride, RHI_BUFFER_USAGE_STORAGE, "forward-librhi libgui vertices") ||
         !write(slot.indices, indices, icount * 4, RHI_BUFFER_USAGE_INDEX, "forward-librhi libgui indices")))
        return false;

    RhiTransition toTarget{};
    toTarget.texture = target;
    toTarget.layout = RHI_LAYOUT_COLOR_TARGET;
    toTarget.discard = clear ? 1 : 0;
    rhiCmdTransition(cl, &toTarget, 1);
    RhiRenderingDesc rd = desc<RhiRenderingDesc>();
    rd.color_count = 1;
    rd.colors[0].texture = target;
    rd.colors[0].load = clear ? RHI_LOAD_CLEAR : RHI_LOAD_LOAD;
    rd.colors[0].store = RHI_STORE_STORE;
    if (clear) std::memcpy(rd.colors[0].clear_color, clear, sizeof rd.colors[0].clear_color);
    rd.width = w;
    rd.height = h;
    rhiCmdBeginRendering(cl, &rd);
    if (drawable) {
        LibguiGlobals g{};
        libgui_frame_globals(ui, &g);
        // Words 1..7 (word 0 is librhi's draw ID): the vertices, the
        // texture, the sampler, the globals.
        uint32_t words[7] = {slot.vertices.buffer.index, 0, m_sampler.index, bits(g.screen_width),
                             bits(g.screen_height), bits(g.scale), bits(output == Output::Linear ? 1.0f : 0.0f)};
        rhiCmdSetPipeline(cl, pipeline);
        rhiCmdSetIndexBuffer(cl, slot.indices.buffer, 0, RHI_INDEX_UINT32);
        uint32_t bound = UINT32_MAX;
        for (uint64_t c = 0; c < ccount; ++c) {
            const LibguiMeshChunk& ch = chunks[c];
            // A frame that built nothing still has a chunk, with no vertices.
            if (ch.vertex_count == 0 || ch.index_count == 0) continue;
            for (uint32_t b = 0; b < ch.batch_count; ++b) {
                const LibguiBatch& d = batches[ch.batch_first + b];
                RhiTexture tex{};
                if (d.texture_kind == 0) {
                    if (d.texture_index < atlas.size()) tex = atlas[d.texture_index].texture;
                } else {
                    auto t = m_textures.find(d.texture_index);
                    if (t != m_textures.end()) tex = t->second;   // unknown: skip, don't guess
                }
                if (!valid(tex) || !d.count) continue;
                if (tex.index != bound) {
                    words[1] = tex.index;
                    rhiCmdSetRootConstants(cl, 1, words, 7);
                    bound = tex.index;
                }
                // Indices count from the chunk's first vertex (the base
                // vertex), batches from its first index.
                rhiCmdDrawIndexed(cl, d.count, 1, uint32_t(ch.index_first + d.first), int32_t(ch.vertex_first), 0, 0);
                ++m_lastDraws;
            }
        }
    }
    rhiCmdEndRendering(cl);
    return true;
}

}  // namespace librhiui

#endif  // ENGINE_WITH_GAME_UI
