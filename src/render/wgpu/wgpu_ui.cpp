// wgpu_ui — the wgpu renderer draws libgui's frames (WO-148): wgpu_ui.h.
#include "render/wgpu/wgpu_ui.h"

#if ENGINE_WITH_GAME_UI
#include "render/ui/libgui_check.h"
#include "wgpu/libgui_wgsl.h"   // kLibguiWgsl: render/ui/shaders/libgui.slang, compiled as the engine builds

#include <libgui.h>

#include <algorithm>
#include <cstring>

namespace wgpuui {
namespace {

WGPUStringView sv(const char* s) { return WGPUStringView{s, WGPU_STRLEN}; }

template <class T> void releaseIf(T& h, void (*fn)(T)) { if (h) fn(h); h = nullptr; }

constexpr uint64_t kGlobalsBytes = 16;   // one vec4: screen size, scale, linear output

}  // namespace

bool UiPass::init(WGPUDevice device, WGPUQueue queue, std::string& error) {
    if (!libguicheck::checkLibrary(error)) return false;
    m_device = device;
    m_queue = queue;
    m_stride = libgui_vertex_stride();

    WGPUShaderSourceWGSL src = WGPU_SHADER_SOURCE_WGSL_INIT;
    src.code = sv(kLibguiWgsl);
    WGPUShaderModuleDescriptor smd = WGPU_SHADER_MODULE_DESCRIPTOR_INIT;
    smd.nextInChain = &src.chain;
    smd.label = sv("forward-wgpu libgui");
    m_module = wgpuDeviceCreateShaderModule(device, &smd);

    WGPUBindGroupLayoutEntry g = WGPU_BIND_GROUP_LAYOUT_ENTRY_INIT;
    g.binding = 0;
    g.visibility = WGPUShaderStage_Vertex | WGPUShaderStage_Fragment;
    g.buffer.type = WGPUBufferBindingType_Uniform;
    WGPUBindGroupLayoutDescriptor gd = WGPU_BIND_GROUP_LAYOUT_DESCRIPTOR_INIT;
    gd.entryCount = 1;
    gd.entries = &g;
    m_globalsLayout = wgpuDeviceCreateBindGroupLayout(device, &gd);

    WGPUBindGroupLayoutEntry t[2] = {WGPU_BIND_GROUP_LAYOUT_ENTRY_INIT, WGPU_BIND_GROUP_LAYOUT_ENTRY_INIT};
    t[0].binding = 0;
    t[0].visibility = WGPUShaderStage_Fragment;
    t[0].texture.sampleType = WGPUTextureSampleType_Float;
    t[0].texture.viewDimension = WGPUTextureViewDimension_2D;
    t[1].binding = 1;
    t[1].visibility = WGPUShaderStage_Fragment;
    t[1].sampler.type = WGPUSamplerBindingType_Filtering;
    WGPUBindGroupLayoutDescriptor td = WGPU_BIND_GROUP_LAYOUT_DESCRIPTOR_INIT;
    td.entryCount = 2;
    td.entries = t;
    m_textureLayout = wgpuDeviceCreateBindGroupLayout(device, &td);

    const WGPUBindGroupLayout groups[2] = {m_globalsLayout, m_textureLayout};
    WGPUPipelineLayoutDescriptor pld = WGPU_PIPELINE_LAYOUT_DESCRIPTOR_INIT;
    pld.bindGroupLayoutCount = 2;
    pld.bindGroupLayouts = groups;
    m_layout = wgpuDeviceCreatePipelineLayout(device, &pld);

    // libgui's contract: bilinear, clamped to the edge.
    WGPUSamplerDescriptor sd = WGPU_SAMPLER_DESCRIPTOR_INIT;
    sd.label = sv("forward-wgpu libgui");
    sd.addressModeU = sd.addressModeV = sd.addressModeW = WGPUAddressMode_ClampToEdge;
    sd.magFilter = sd.minFilter = WGPUFilterMode_Linear;
    m_sampler = wgpuDeviceCreateSampler(device, &sd);

    if (!m_module || !m_globalsLayout || !m_textureLayout || !m_layout || !m_sampler) {
        error = "the UI pass's objects could not be made (see wgpu's error above)";
        shutdown();
        return false;
    }
    return true;
}

void UiPass::shutdown() {
    for (auto& [ui, atlas] : m_atlases) destroyAtlas(atlas);
    m_atlases.clear();
    for (auto& [view, grp] : m_groups) wgpuBindGroupRelease(grp);
    m_groups.clear();
    m_textures.clear();   // registered views are the caller's
    for (auto& [f, p] : m_pipelines) wgpuRenderPipelineRelease(p);
    m_pipelines.clear();
    for (Slot& s : m_slots) {
        releaseIf(s.globalsGroup, wgpuBindGroupRelease);
        releaseIf(s.vertices, wgpuBufferRelease);
        releaseIf(s.indices, wgpuBufferRelease);
        releaseIf(s.globals, wgpuBufferRelease);
    }
    m_slots.clear();
    releaseIf(m_sampler, wgpuSamplerRelease);
    releaseIf(m_layout, wgpuPipelineLayoutRelease);
    releaseIf(m_textureLayout, wgpuBindGroupLayoutRelease);
    releaseIf(m_globalsLayout, wgpuBindGroupLayoutRelease);
    releaseIf(m_module, wgpuShaderModuleRelease);
    m_device = nullptr;
    m_queue = nullptr;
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

uint64_t UiPass::registerTexture(WGPUTextureView view) {
    const uint64_t id = m_nextTexture++;
    m_textures[id] = view;
    return id;
}

void UiPass::releaseTexture(uint64_t id) {
    auto it = m_textures.find(id);
    if (it == m_textures.end()) return;
    forgetView(it->second);
    m_textures.erase(it);
}

void UiPass::forgetView(WGPUTextureView view) {
    auto it = m_groups.find(view);
    if (it == m_groups.end()) return;
    wgpuBindGroupRelease(it->second);   // a pass recorded with it keeps it alive
    m_groups.erase(it);
}

void UiPass::destroyAtlas(Atlas& atlas) {
    for (AtlasPage& p : atlas) {
        if (p.view) forgetView(p.view);
        releaseIf(p.view, wgpuTextureViewRelease);
        releaseIf(p.texture, wgpuTextureRelease);
    }
    atlas.clear();
}

// One R8 texture per atlas page, written again each time the page's version
// moves (a page's version counts the glyphs added to that Ui's atlas, so two
// Uis reach the same version with different pixels: atlases are per Ui), and
// made again only when its size changes. A page of size 0 is a released
// slot: nothing draws from it.
void UiPass::uploadAtlas(LibguiUi* ui, Atlas& atlas) {
    uint64_t count = 0;
    const LibguiAtlasPage* pages = libgui_frame_atlas_pages(ui, &count);
    if (!pages) return;
    if (atlas.size() < count) atlas.resize(count);
    for (uint64_t i = 0; i < count; ++i) {
        const LibguiAtlasPage& src = pages[i];
        AtlasPage& dst = atlas[i];
        if (!src.data || src.size == 0 || src.version == dst.version) continue;
        if (dst.size != src.size) {
            if (dst.view) forgetView(dst.view);
            releaseIf(dst.view, wgpuTextureViewRelease);
            releaseIf(dst.texture, wgpuTextureRelease);
            WGPUTextureDescriptor td = WGPU_TEXTURE_DESCRIPTOR_INIT;
            td.label = sv("forward-wgpu libgui atlas");
            td.usage = WGPUTextureUsage_TextureBinding | WGPUTextureUsage_CopyDst;
            td.size = {src.size, src.size, 1};
            td.format = WGPUTextureFormat_R8Unorm;
            dst.texture = wgpuDeviceCreateTexture(m_device, &td);
            dst.view = dst.texture ? wgpuTextureCreateView(dst.texture, nullptr) : nullptr;
            dst.size = dst.view ? src.size : 0;
            if (!dst.view) continue;
        }
        WGPUTexelCopyTextureInfo to = WGPU_TEXEL_COPY_TEXTURE_INFO_INIT;
        to.texture = dst.texture;
        WGPUTexelCopyBufferLayout layout = WGPU_TEXEL_COPY_BUFFER_LAYOUT_INIT;
        layout.bytesPerRow = src.size;
        layout.rowsPerImage = src.size;
        const WGPUExtent3D extent{src.size, src.size, 1};
        wgpuQueueWriteTexture(m_queue, &to, src.data, size_t(src.size) * src.size, &layout, &extent);
        dst.version = src.version;
        ++m_atlasUploads;
    }
}

WGPURenderPipeline UiPass::pipelineFor(WGPUTextureFormat format) {
    auto it = m_pipelines.find(uint32_t(format));
    if (it != m_pipelines.end()) return it->second;

    // libgui's vertex, attribute i at location i (libgui.slang's TEXCOORDi).
    WGPUVertexAttribute attrs[libguicheck::kAttributes];
    uint32_t offset = 0;
    for (uint32_t i = 0; i < libguicheck::kAttributes; ++i) {
        attrs[i] = WGPU_VERTEX_ATTRIBUTE_INIT;
        attrs[i].format = libguicheck::kVertex[i].floats == 2 ? WGPUVertexFormat_Float32x2 : WGPUVertexFormat_Float32x4;
        attrs[i].offset = offset;
        attrs[i].shaderLocation = i;
        offset += libguicheck::kVertex[i].floats * 4;
    }
    WGPUVertexBufferLayout vbl = WGPU_VERTEX_BUFFER_LAYOUT_INIT;
    vbl.stepMode = WGPUVertexStepMode_Vertex;
    vbl.arrayStride = m_stride;
    vbl.attributeCount = libguicheck::kAttributes;
    vbl.attributes = attrs;

    // Premultiplied: the shader's output is.
    WGPUBlendState blend = WGPU_BLEND_STATE_INIT;
    blend.color = {WGPUBlendOperation_Add, WGPUBlendFactor_One, WGPUBlendFactor_OneMinusSrcAlpha};
    blend.alpha = {WGPUBlendOperation_Add, WGPUBlendFactor_One, WGPUBlendFactor_OneMinusSrcAlpha};
    WGPUColorTargetState target = WGPU_COLOR_TARGET_STATE_INIT;
    target.format = format;
    target.blend = &blend;
    target.writeMask = WGPUColorWriteMask_All;
    WGPUFragmentState fs = WGPU_FRAGMENT_STATE_INIT;
    fs.module = m_module;
    fs.entryPoint = sv("fsMain");
    fs.targetCount = 1;
    fs.targets = &target;

    WGPURenderPipelineDescriptor pd = WGPU_RENDER_PIPELINE_DESCRIPTOR_INIT;
    pd.label = sv("forward-wgpu libgui");
    pd.layout = m_layout;
    pd.vertex.module = m_module;
    pd.vertex.entryPoint = sv("vsMain");
    pd.vertex.bufferCount = 1;
    pd.vertex.buffers = &vbl;
    pd.primitive.topology = WGPUPrimitiveTopology_TriangleList;
    pd.primitive.cullMode = WGPUCullMode_None;   // libgui's triangles come in either winding
    pd.fragment = &fs;
    WGPURenderPipeline p = wgpuDeviceCreateRenderPipeline(m_device, &pd);
    if (p) m_pipelines[uint32_t(format)] = p;
    return p;
}

WGPUBindGroup UiPass::textureGroup(WGPUTextureView view) {
    auto it = m_groups.find(view);
    if (it != m_groups.end()) return it->second;
    WGPUBindGroupEntry e[2] = {WGPU_BIND_GROUP_ENTRY_INIT, WGPU_BIND_GROUP_ENTRY_INIT};
    e[0].binding = 0;
    e[0].textureView = view;
    e[1].binding = 1;
    e[1].sampler = m_sampler;
    WGPUBindGroupDescriptor d = WGPU_BIND_GROUP_DESCRIPTOR_INIT;
    d.layout = m_textureLayout;
    d.entryCount = 2;
    d.entries = e;
    WGPUBindGroup g = wgpuDeviceCreateBindGroup(m_device, &d);
    if (g) m_groups[view] = g;
    return g;
}

// Grown to the next power of two past `need`, never shrunk.
bool UiPass::fit(WGPUBuffer& buf, uint64_t& have, uint64_t need, WGPUBufferUsage usage, const char* label) {
    if (buf && have >= need) return true;
    uint64_t size = 4096;
    while (size < need) size *= 2;
    releaseIf(buf, wgpuBufferRelease);
    WGPUBufferDescriptor d = WGPU_BUFFER_DESCRIPTOR_INIT;
    d.label = sv(label);
    d.size = size;
    d.usage = usage | WGPUBufferUsage_CopyDst;
    buf = wgpuDeviceCreateBuffer(m_device, &d);
    have = buf ? size : 0;
    return buf != nullptr;
}

bool UiPass::encode(WGPUCommandEncoder enc, LibguiUi* ui, WGPUTextureView target, WGPUTextureFormat format,
                    uint32_t w, uint32_t h, const float* clear, Output output) {
    m_lastDraws = 0;
    auto found = m_atlases.find(ui);
    if (found == m_atlases.end() || !m_device || !target || !w || !h) return false;
    Atlas& atlas = found->second;
    uploadAtlas(ui, atlas);
    WGPURenderPipeline pipeline = pipelineFor(format);
    if (!pipeline) return false;

    if (m_cursor >= m_slots.size()) m_slots.resize(m_cursor + 1);
    Slot& slot = m_slots[m_cursor++];

    LibguiGlobals g{};
    libgui_frame_globals(ui, &g);
    const float globals[4] = {g.screen_width, g.screen_height, g.scale, output == Output::Linear ? 1.0f : 0.0f};
    if (!slot.globals) {
        uint64_t have = 0;
        fit(slot.globals, have, kGlobalsBytes, WGPUBufferUsage_Uniform, "forward-wgpu libgui globals");
        WGPUBindGroupEntry e = WGPU_BIND_GROUP_ENTRY_INIT;
        e.binding = 0;
        e.buffer = slot.globals;
        e.size = kGlobalsBytes;
        WGPUBindGroupDescriptor d = WGPU_BIND_GROUP_DESCRIPTOR_INIT;
        d.layout = m_globalsLayout;
        d.entryCount = 1;
        d.entries = &e;
        if (slot.globals) slot.globalsGroup = wgpuDeviceCreateBindGroup(m_device, &d);
    }
    if (!slot.globalsGroup) return false;
    wgpuQueueWriteBuffer(m_queue, slot.globals, 0, globals, sizeof globals);

    uint64_t vcount = 0, icount = 0, bcount = 0, ccount = 0;
    const void* verts = libgui_mesh_vertices(ui, &vcount);
    const uint32_t* indices = libgui_mesh_indices(ui, &icount);
    const LibguiBatch* batches = libgui_mesh_batches(ui, &bcount);
    const LibguiMeshChunk* chunks = libgui_mesh_chunks(ui, &ccount);
    const bool drawable = verts && indices && batches && chunks && vcount && icount;
    if (drawable) {
        const uint64_t vbytes = vcount * m_stride, ibytes = icount * 4;
        if (!fit(slot.vertices, slot.vertexBytes, vbytes, WGPUBufferUsage_Vertex, "forward-wgpu libgui vertices") ||
            !fit(slot.indices, slot.indexBytes, ibytes, WGPUBufferUsage_Index, "forward-wgpu libgui indices"))
            return false;
        wgpuQueueWriteBuffer(m_queue, slot.vertices, 0, verts, size_t(vbytes));
        wgpuQueueWriteBuffer(m_queue, slot.indices, 0, indices, size_t(ibytes));
    }

    WGPURenderPassColorAttachment ca = WGPU_RENDER_PASS_COLOR_ATTACHMENT_INIT;
    ca.view = target;
    ca.loadOp = clear ? WGPULoadOp_Clear : WGPULoadOp_Load;
    ca.storeOp = WGPUStoreOp_Store;
    if (clear) ca.clearValue = {clear[0], clear[1], clear[2], clear[3]};
    WGPURenderPassDescriptor rp = WGPU_RENDER_PASS_DESCRIPTOR_INIT;
    rp.label = sv("forward-wgpu libgui");
    rp.colorAttachmentCount = 1;
    rp.colorAttachments = &ca;
    WGPURenderPassEncoder pass = wgpuCommandEncoderBeginRenderPass(enc, &rp);
    if (drawable) {
        wgpuRenderPassEncoderSetPipeline(pass, pipeline);
        wgpuRenderPassEncoderSetBindGroup(pass, 0, slot.globalsGroup, 0, nullptr);
        wgpuRenderPassEncoderSetVertexBuffer(pass, 0, slot.vertices, 0, vcount * m_stride);
        wgpuRenderPassEncoderSetIndexBuffer(pass, slot.indices, WGPUIndexFormat_Uint32, 0, icount * 4);
        WGPUBindGroup bound = nullptr;
        for (uint64_t c = 0; c < ccount; ++c) {
            const LibguiMeshChunk& ch = chunks[c];
            // A frame that built nothing still has a chunk, with no vertices.
            if (ch.vertex_count == 0 || ch.index_count == 0) continue;
            for (uint32_t b = 0; b < ch.batch_count; ++b) {
                const LibguiBatch& d = batches[ch.batch_first + b];
                WGPUTextureView view = nullptr;
                if (d.texture_kind == 0) {
                    if (d.texture_index < atlas.size()) view = atlas[d.texture_index].view;
                } else {
                    auto t = m_textures.find(d.texture_index);
                    if (t != m_textures.end()) view = t->second;   // unknown: skip, don't guess
                }
                if (!view || !d.count) continue;
                WGPUBindGroup tg = textureGroup(view);
                if (!tg) continue;
                if (tg != bound) {
                    wgpuRenderPassEncoderSetBindGroup(pass, 1, tg, 0, nullptr);
                    bound = tg;
                }
                // Indices count from the chunk's first vertex, batches from
                // its first index.
                wgpuRenderPassEncoderDrawIndexed(pass, d.count, 1, ch.index_first + d.first,
                                                 int32_t(ch.vertex_first), 0);
                ++m_lastDraws;
            }
        }
    }
    wgpuRenderPassEncoderEnd(pass);
    wgpuRenderPassEncoderRelease(pass);
    return true;
}

}  // namespace wgpuui

#endif  // ENGINE_WITH_GAME_UI
