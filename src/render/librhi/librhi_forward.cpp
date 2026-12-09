// librhi_forward.cpp — the shadow, opaque and output passes on librhi.
// See librhi_forward.h.
#include "render/librhi/librhi_forward.h"

#include <algorithm>
#include <cmath>
#include <cstring>

#include <bx/math.h>

#include "core/cube_lut.h"
#include "core/debug_draw.h"
#include "core/logger.h"
#include "core/profiler.h"
#include "render/librhi/librhi_gpu.h"
#include "render/material.h"
#include "render/material_registry.h"
#include "render/mesh.h"
#include "render/pipeline/debug_lines.h"
#include "render/pipeline/skin_gather.h"
#include "render/submesh_expand.h"
#include "render/texture.h"
#include "render/texture_registry.h"
#include "render/world/shadow_setup.h"

#include <assetlib/mesh_asset.h>

namespace librhifwd {
namespace {

// shaders/librhi/standard.slang and output.slang, compiled to metallibs as the
// engine builds (engine_slang_metallib_header).
#include "librhi/standard_metallib.h"
#include "librhi/output_metallib.h"
#include "librhi/lines_metallib.h"

constexpr RhiFormat kHdrFormat = RHI_FORMAT_RGBA16_FLOAT;
constexpr RhiFormat kDepthFormat = RHI_FORMAT_D32_FLOAT;

// standard.slang's layouts (natural: every member 4-byte, the float4s first).
// Frame, in floats: viewProj 0, camPos 16, lightParams 20, lightViewProj 24,
// shadowMtx 40, shadowParams 56, lights 60: wgpu's, member for member.
constexpr uint32_t kLightViewProj = 24, kShadowMtx = 40, kShadowParams = 56, kLights = 60;
constexpr uint64_t kFrameBytes = 4 * (kLights + 16 * rworld::kMaxLights);
constexpr uint32_t kDrawWords = 24;       // model (16), material, boneBase, boneCount, vertexBuffer, vertexFlags, 3 pad
constexpr uint32_t kMaterialFloats = 16;  // colorFactor, params, texFlags, textures (uint4)
constexpr uint64_t kDisplayBytes = 64;

// A skinned item's mesh carries both (standard.slang's `skinned`).
constexpr uint32_t kSkinFlags = assetlib::VF_JOINTS | assetlib::VF_WEIGHTS;

// The root constants' user words (standard.slang's header; output.slang's 0..4).
enum : uint32_t { kWordFrame, kWordDraws, kWordMaterials, kWordBones, kWordShadow, kWordSampler, kWordLines,
                  kSceneWords };

template <class T> T desc() {
    T d{};
    d.struct_size = uint32_t(sizeof(T));
    return d;
}
bool valid(RhiTexture t) { return t.generation != 0; }
bool valid(RhiBuffer b) { return b.generation != 0; }
bool valid(RhiPipeline p) { return p.generation != 0; }

RhiShaderBytes stage(const unsigned char* lib, size_t size, const char* entry) { return {lib, size, entry, {0, 0}}; }


} // namespace

bool ForwardPass::init(RhiDevice* device, RhiFormat targetFormat, const Fallbacks& fallbacks, std::string& why) {
    m_device = device;
    m_targetFormat = targetFormat;
    m_fallbacks = fallbacks;
    const size_t stdSize = size_t(kStandardMetallib_size), outSize = size_t(kOutputMetallib_size);

    // The opaque pass: bgfx's state, counter-clockwise front faces, back faces
    // culled unless the mesh or material is double-sided (pass_states.h),
    // depth Less into a [0, 1] buffer cleared to 1 (librhi's default is
    // reversed-Z; the engine's projection is not).
    RhiGraphicsPipelineDesc pd = desc<RhiGraphicsPipelineDesc>();
    pd.vertex = stage(kStandardMetallib, stdSize, "vsMain");
    pd.fragment = stage(kStandardMetallib, stdSize, "fsMain");
    pd.color_formats[0] = kHdrFormat;
    pd.color_count = 1;
    pd.depth_format = kDepthFormat;
    pd.depth_compare = RHI_COMPARE_LESS;
    pd.front_face = RHI_FRONT_FACE_COUNTER_CLOCKWISE;
    pd.cull = RHI_CULL_BACK;
    pd.debug_name = "forward-librhi standard";
    if (rhiCreateGraphicsPipeline(device, &pd, &m_culled) != RHI_SUCCESS) m_culled = {};
    pd.cull = RHI_CULL_NONE;
    pd.debug_name = "forward-librhi standard, double-sided";
    if (rhiCreateGraphicsPipeline(device, &pd, &m_doubleSided) != RHI_SUCCESS) m_doubleSided = {};
    // The casters: depth only, bgfx's shadow state (depth Less, back faces
    // culled, CCW front: passstate::shadowCaster).
    RhiGraphicsPipelineDesc sd = desc<RhiGraphicsPipelineDesc>();
    sd.vertex = stage(kStandardMetallib, stdSize, "vsShadow");
    sd.fragment = stage(kStandardMetallib, stdSize, "fsShadow");
    sd.depth_format = kDepthFormat;
    sd.depth_compare = RHI_COMPARE_LESS;
    sd.front_face = RHI_FRONT_FACE_COUNTER_CLOCKWISE;
    sd.cull = RHI_CULL_BACK;
    sd.debug_name = "forward-librhi shadow";
    if (rhiCreateGraphicsPipeline(device, &sd, &m_shadow) != RHI_SUCCESS) m_shadow = {};
    // The output pass: one triangle, no depth.
    RhiGraphicsPipelineDesc od = desc<RhiGraphicsPipelineDesc>();
    od.vertex = stage(kOutputMetallib, outSize, "vsMain");
    od.fragment = stage(kOutputMetallib, outSize, "fsMain");
    od.color_formats[0] = targetFormat;
    od.color_count = 1;
    od.cull = RHI_CULL_NONE;
    od.debug_name = "forward-librhi output";
    if (rhiCreateGraphicsPipeline(device, &od, &m_output) != RHI_SUCCESS) m_output = {};
    // Debug lines: a line list into the HDR target, depth-tested, not written.
    RhiGraphicsPipelineDesc ld = desc<RhiGraphicsPipelineDesc>();
    const size_t linesSize = size_t(kLinesMetallib_size);
    ld.vertex = stage(kLinesMetallib, linesSize, "vsMain");
    ld.fragment = stage(kLinesMetallib, linesSize, "fsMain");
    ld.color_formats[0] = kHdrFormat;
    ld.color_count = 1;
    ld.depth_format = kDepthFormat;
    ld.depth_compare = RHI_COMPARE_LESS;
    ld.disable_depth_write = 1;
    ld.topology = RHI_TOPOLOGY_LINE_LIST;
    ld.cull = RHI_CULL_NONE;
    ld.debug_name = "forward-librhi debug lines";
    if (rhiCreateGraphicsPipeline(device, &ld, &m_lines) != RHI_SUCCESS) m_lines = {};
    if (!valid(m_culled) || !valid(m_doubleSided) || !valid(m_shadow) || !valid(m_output) || !valid(m_lines)) {
        why = std::string("a forward pipeline was refused: ") + rhiGetLastErrorMessage();
        return false;
    }

    RhiSamplerDesc smp = desc<RhiSamplerDesc>();
    smp.min_mag = RHI_FILTER_NEAREST;
    smp.mip = RHI_FILTER_NEAREST;
    smp.address = RHI_ADDRESS_CLAMP;
    RhiTextureDesc lut = desc<RhiTextureDesc>();
    lut.dimension = RHI_TEXTURE_3D;
    lut.format = kHdrFormat;
    lut.width = lut.height = lut.depth_or_layers = 1;
    lut.debug_name = "forward-librhi no LUT";
    RhiSamplerDesc ls = desc<RhiSamplerDesc>();   // linear, clamped: the trilinear grade
    ls.min_mag = RHI_FILTER_LINEAR;
    ls.mip = RHI_FILTER_NEAREST;
    ls.address = RHI_ADDRESS_CLAMP;
    if (rhiCreateSampler(device, &smp, &m_point) != RHI_SUCCESS || rhiCreateSampler(device, &ls, &m_lutSampler) != RHI_SUCCESS
        || rhiCreateTexture(device, &lut, &m_noLut) != RHI_SUCCESS) {
        why = std::string("the output pass's sampler or stand-in LUT: ") + rhiGetLastErrorMessage();
        return false;
    }

    // Two marks a frame in flight, where the device keeps time.
    if (const uint64_t hz = rhiGetTimestampFrequency(device)) {
        bool made = true;
        for (FrameSet& set : m_sets) made &= rhiCreateTimestampHeap(device, 2, &set.timestamps) == RHI_SUCCESS;
        if (made) m_tickMs = 1000.0 / double(hz);
    }
    m_parallel = rworld::ParallelForFn{};
    return true;
}

void ForwardPass::releaseBuffer(Buffer& b) {
    if (valid(b.buffer)) rhiDestroyBuffer(m_device, b.buffer);
    b = {};
}

void ForwardPass::release() {
    if (!m_device) return;
    for (FrameSet& s : m_sets) {
        releaseBuffer(s.frame);
        releaseBuffer(s.display);
        releaseBuffer(s.draws);
        releaseBuffer(s.materials);
        releaseBuffer(s.bones);
        releaseBuffer(s.lines);
        if (s.timestamps.generation) rhiDestroyTimestampHeap(m_device, s.timestamps);
        s = {};
    }
    for (RhiPipeline* p : {&m_culled, &m_doubleSided, &m_shadow, &m_output, &m_lines})
        if (valid(*p)) { rhiDestroyPipeline(m_device, *p); *p = {}; }
    for (RhiTexture* t : {&m_noLut, &m_lut, &m_shadowMap, &m_hdr, &m_depth})
        if (valid(*t)) { rhiDestroyTexture(m_device, *t); *t = {}; }
    for (RhiSampler* smp : {&m_point, &m_lutSampler})
        if (smp->generation) { rhiDestroySampler(m_device, *smp); *smp = {}; }
    if (valid(m_lutStaging)) rhiDestroyBuffer(m_device, m_lutStaging);
    m_lutStaging = {};
    m_lutSource.reset();
    m_device = nullptr;
    m_shadowMapSize = 0;
    m_w = m_h = 0;
}

// Grown to fit (to the next power of two), its old self destroyed: librhi
// defers that until the GPU is done with it.
bool ForwardPass::write(Buffer& b, const void* data, uint64_t bytes, const char* label) {
    if (bytes > b.capacity) {
        releaseBuffer(b);
        uint64_t cap = 256;
        while (cap < bytes) cap *= 2;
        RhiBufferDesc bd = desc<RhiBufferDesc>();
        bd.usage = RHI_BUFFER_USAGE_STORAGE;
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
    std::memcpy(b.mapped, data, bytes);
    rhiFlushBuffer(m_device, b.buffer, 0, bytes);
    return true;
}

std::pair<uint32_t, uint32_t> ForwardPass::appendBones(const RenderItem& it, const SubmeshRange* range) {
    const bool useMap = range && range->boneMapCount && !it.mesh->boneMap.empty() &&
                        size_t(range->boneMapOffset) + range->boneMapCount <= it.mesh->boneMap.size();
    m_boneScratch.resize(size_t(skin::kDrawBones) * 16);
    const skin::Upload up = skin::gatherBones(it.boneMatrices, uint32_t(it.boneCount),
                                              useMap ? it.mesh->boneMap.data() + range->boneMapOffset : nullptr,
                                              useMap ? range->boneMapCount : 0, m_boneScratch.data());
    const uint32_t base = uint32_t(m_boneData.size() / 16);
    m_boneData.insert(m_boneData.end(), up.matrices, up.matrices + size_t(up.count) * 16);
    m_stats.bonesUploaded += up.count;
    return {base, up.count};
}

// One per-draw entry: the model matrix as columns, then the material, the
// bones and the mesh as the shader's u32s.
void ForwardPass::appendDraw(const RenderItem& it, uint32_t material, std::pair<uint32_t, uint32_t> bones,
                             uint32_t vertexBuffer, uint32_t vertexFlags) {
    const size_t at = m_drawData.size();
    m_drawData.resize(at + kDrawWords, 0);
    std::memcpy(&m_drawData[at], it.model.ptr(), 64);
    m_drawData[at + 16] = material;
    m_drawData[at + 17] = bones.first;
    m_drawData[at + 18] = bones.second;
    m_drawData[at + 19] = vertexBuffer;
    m_drawData[at + 20] = vertexFlags;
}

bool ForwardPass::ensureShadowMap() {
    if (valid(m_shadowMap) && m_shadowMapSize == m_shadowSize) return true;
    if (valid(m_shadowMap)) rhiDestroyTexture(m_device, m_shadowMap);
    m_shadowMap = {};
    m_shadowMapSize = 0;
    RhiTextureDesc td = desc<RhiTextureDesc>();
    td.dimension = RHI_TEXTURE_2D;
    td.format = kDepthFormat;
    td.width = td.height = m_shadowSize;
    td.usage = RHI_TEXTURE_USAGE_DEPTH_STENCIL | RHI_TEXTURE_USAGE_SAMPLED;
    td.debug_name = "forward-librhi shadow map";
    if (rhiCreateTexture(m_device, &td, &m_shadowMap) != RHI_SUCCESS) {
        LOG_ERROR("Renderer", "forward-librhi: the shadow map could not be made: %s", rhiGetLastErrorMessage());
        m_shadowMap = {};
        return false;
    }
    m_shadowMapSize = m_shadowSize;
    return true;
}

// The caster light and its casters: culled against the light, sorted, and
// recorded as instanced runs of the whole mesh (a depth-only draw binds no
// material, so a mesh whose ranges tile its indices is one draw), their
// entries appended to the frame's per-draw data. wgpu's rule, run for run.
void ForwardPass::prepareShadow(const RenderView& v, const rworld::PackedLights& lights, float* frame) {
    m_shadowRuns.clear();
    shadowsetup::Caster sl;
    m_shadowActive = shadowsetup::find(v.lights, lights, /*homogeneousDepth*/ false,
                                       /*originBottomLeft*/ false, sl) && ensureShadowMap();
    m_stats.shadowed = m_shadowActive;
    if (!m_shadowActive) return;
    std::memcpy(frame + kLightViewProj, sl.viewProj, 64);
    std::memcpy(frame + kShadowMtx, sl.shadowMtx, 64);
    const float params[4] = {1.0f, shadowsetup::kBias, 1.0f / float(m_shadowMapSize), float(sl.index)};
    std::memcpy(frame + kShadowParams, params, 16);

    { ENGINE_PROFILE_SCOPE("Render.shadowCull");
      rworld::buildVisibleSet(v.world(), sl.camera, m_shadowVisible, &m_parallel); }
    m_stats.shadowConsidered = m_shadowVisible.consideredCount;
    m_stats.shadowCulled = m_shadowVisible.culledCount;
    const auto& list = m_shadowVisible.draws;
    for (std::size_t di = 0; di < list.size();) {
        const std::size_t runLen = rworld::batchRunLength(m_shadowVisible, di);
        const RenderItem& it = v.items[list[di].index];
        const std::size_t first = di;
        di += runLen;
        if (!it.mesh) continue;
        const librhigpu::VertexBuffer vb = librhigpu::vertexBuffer(m_device, it.mesh->vbh);
        const librhigpu::IndexBuffer ib = librhigpu::indexBuffer(m_device, it.mesh->ibh);
        const uint64_t indexBytes = uint64_t(it.mesh->indexCount) * (ib.use32 ? 4 : 2);
        if (!valid(vb.buffer) || !valid(ib.buffer) || indexBytes > ib.bytes || !it.mesh->indexCount) continue;
        Run r;
        r.indices = ib.buffer;
        r.use32 = ib.use32;
        const bool skinned = it.boneMatrices && it.boneCount > 0 && (vb.flags & kSkinFlags) == kSkinFlags;
        if (skinned) {
            // Each item its own bones: a draw per item, or per range when the
            // ranges' bone maps differ or the ranges do not tile (bgfx's rule).
            const auto& subs = it.mesh->submeshes;
            bool oneMap = true;
            for (const auto& sm : subs)
                oneMap &= sm.boneMapOffset == subs.front().boneMapOffset && sm.boneMapCount == subs.front().boneMapCount;
            const bool whole = subs.empty() || (it.mesh->submeshesTile() && (it.mesh->boneMap.empty() || oneMap));
            for (std::size_t k = 0; k < runLen; ++k) {
                const RenderItem& ri = v.items[list[first + k].index];
                r.instances = 1;
                if (whole) {
                    r.firstEntry = uint32_t(m_drawData.size() / kDrawWords);
                    appendDraw(ri, 0, appendBones(ri, subs.empty() ? nullptr : &subs.front()), vb.buffer.index, vb.flags);
                    r.firstIndex = 0;
                    r.indexCount = it.mesh->indexCount;
                    m_shadowRuns.push_back(r);
                } else {
                    for (const SubmeshRange& sm : subs) {
                        if (!sm.indexCount) continue;
                        r.firstEntry = uint32_t(m_drawData.size() / kDrawWords);
                        appendDraw(ri, 0, appendBones(ri, &sm), vb.buffer.index, vb.flags);
                        r.firstIndex = sm.indexOffset;
                        r.indexCount = sm.indexCount;
                        m_shadowRuns.push_back(r);
                    }
                }
                ++m_stats.shadowInstances;
            }
            continue;
        }
        r.firstEntry = uint32_t(m_drawData.size() / kDrawWords);
        r.instances = uint32_t(runLen);
        for (std::size_t k = 0; k < runLen; ++k)
            appendDraw(v.items[list[first + k].index], 0, {0, 0}, vb.buffer.index, vb.flags);
        if (it.mesh->submeshes.empty() || it.mesh->submeshesTile()) {
            r.firstIndex = 0;
            r.indexCount = it.mesh->indexCount;
            m_shadowRuns.push_back(r);
        } else {
            for (const SubmeshRange& sm : it.mesh->submeshes) {
                if (!sm.indexCount) continue;
                r.firstIndex = sm.indexOffset;
                r.indexCount = sm.indexCount;
                m_shadowRuns.push_back(r);
            }
        }
        m_stats.shadowInstances += r.instances;
    }
}

void ForwardPass::prepare(const RenderView& v, const MaterialRegistry& materials, const TextureRegistry& textures) {
    ++m_frameNo;
    m_stats = {};
    m_runs.clear();
    m_shadowRuns.clear();
    m_drawData.clear();
    m_materialData.clear();
    m_boneData.clear();
    m_materialSlot.clear();
    m_prepared = false;
    if (!m_device) return;

    // The next set: the GPU done with it (the frame that wrote it is two
    // submissions old), and its time read.
    m_set = (m_set + 1) % kFramesInFlight;
    FrameSet& set = m_sets[m_set];
    if (set.done) {
        rhiWait(m_device, RHI_QUEUE_GRAPHICS, set.done);
        uint64_t ticks[2] = {};
        if (set.timed && rhiReadTimestamps(m_device, set.timestamps, 0, 2, ticks) == RHI_SUCCESS
            && ticks[1] > ticks[0])
            m_gpuMs = double(ticks[1] - ticks[0]) * m_tickMs;
        set.done = 0;
        set.timed = false;
    }

    { ENGINE_PROFILE_SCOPE("Render.cull");
      rworld::buildVisibleSet(v.world(), v.camera(), m_visible, &m_parallel); }
    m_stats.considered = m_visible.consideredCount;
    m_stats.culled = m_visible.culledCount;
    const std::vector<rworld::VisibleDraw>& list = expandSubmeshes(v.items, m_visible.draws, m_expanded, m_scratch);

    ENGINE_PROFILE_SCOPE("Render.pack");
    // A material's entry, once per frame: its parameters and its textures'
    // bindless indices. None (or one that does not resolve) gets the
    // standard defaults and the fallbacks.
    auto slotFor = [&](MaterialHandle mh) -> uint32_t {
        const Material* mat = mh.valid() ? materials.getMaterial(mh) : nullptr;
        const uint32_t key = mat ? mh.id : UINT32_MAX;
        if (auto it = m_materialSlot.find(key); it != m_materialSlot.end()) return it->second;
        float entry[kMaterialFloats] = {1, 1, 1, 1, 0, Material::kStdDefaultRoughness, 0, 0, 0, 0, 0, 0};
        uint32_t tex[2] = {m_fallbacks.white.index, m_fallbacks.flatNormal.index};
        if (mat) {
            if (!mat->shaderName.empty() && mat->shaderName != Material::kStdName && !m_warnedShader) {
                m_warnedShader = true;
                LOG_WARN("Renderer", "forward-librhi: material %u uses shader \"%s\"; a material's own "
                         "shader is not drawn on librhi yet, so it draws with the standard one",
                         mh.id, mat->shaderName.c_str());
            }
            if (const float* c = mat->block(Material::kStdColorBlock, 4)) std::memcpy(entry, c, 16);
            if (const float* p = mat->block(Material::kStdParamsBlock, 4)) std::memcpy(entry + 4, p, 16);
            const char* names[2] = {"baseColor", "normalMap"};
            for (int k = 0; k < 2; ++k)
                for (const auto& tb : mat->textureBinds) {
                    if (tb.name != names[k]) continue;
                    if (tb.fallback == "flatNormal") tex[k] = m_fallbacks.flatNormal.index;
                    else if (tb.fallback == "white") tex[k] = m_fallbacks.white.index;
                    const Texture* t = tb.texture.valid() ? textures.getTexture(tb.texture) : nullptr;
                    const RhiTexture rt = t ? librhigpu::texture(m_device, t->handle) : RhiTexture{};
                    if (valid(rt)) {
                        tex[k] = rt.index;
                        entry[8 + k] = 1.0f;   // texFlags: bgfx sets them for a resolved texture
                    }
                }
        }
        std::memcpy(entry + 12, &tex[0], 4);
        std::memcpy(entry + 13, &tex[1], 4);
        const uint32_t slot = uint32_t(m_materialData.size() / kMaterialFloats);
        m_materialData.insert(m_materialData.end(), entry, entry + kMaterialFloats);
        m_materialSlot.emplace(key, slot);
        return slot;
    };

    for (std::size_t di = 0; di < list.size();) {
        const std::size_t runLen = rworld::batchRunLength(list, di);
        const rworld::VisibleDraw& d = list[di];
        const RenderItem& it = v.items[d.index];
        di += runLen;
        const librhigpu::VertexBuffer vb = librhigpu::vertexBuffer(m_device, it.mesh->vbh);
        const librhigpu::IndexBuffer ib = librhigpu::indexBuffer(m_device, it.mesh->ibh);
        const bool whole = d.submesh == rworld::VisibleDraw::kWholeMesh || d.submesh >= it.mesh->submeshes.size();
        const SubmeshRange* sub = whole ? nullptr : &it.mesh->submeshes[d.submesh];
        Run r;
        r.firstIndex = sub ? sub->indexOffset : 0;
        r.indexCount = sub ? sub->indexCount : it.mesh->indexCount;
        const uint64_t indexEnd = (uint64_t(r.firstIndex) + r.indexCount) * (ib.use32 ? 4 : 2);
        if (!valid(vb.buffer) || !valid(ib.buffer) || indexEnd > ib.bytes || !r.indexCount
            || !(vb.flags & assetlib::VF_POSITION)) {
            m_stats.skippedForeign += uint32_t(runLen);
            if (!m_warnedForeign) {
                m_warnedForeign = true;
                LOG_WARN("Renderer", "forward-librhi: a mesh whose buffers are not this renderer's "
                         "(or whose range is past them) is not drawn");
            }
            continue;
        }
        const MaterialHandle drawMat = (sub && sub->material.valid()) ? sub->material : it.material;
        const Material* mat = drawMat.valid() ? materials.getMaterial(drawMat) : nullptr;
        const uint32_t slot = slotFor(drawMat);
        r.indices = ib.buffer;
        r.use32 = ib.use32;
        r.doubleSided = it.mesh->doubleSided || (mat && mat->doubleSided);
        const bool skinned = it.boneMatrices && it.boneCount > 0 && (vb.flags & kSkinFlags) == kSkinFlags;
        if (skinned) {
            // Not expanded (submesh_expand.h): each item draws its ranges in
            // turn, each with its material and its range's bones; ranges with
            // one bone map share one upload.
            const auto& subs = it.mesh->submeshes;
            for (std::size_t k = 0; k < runLen; ++k) {
                const RenderItem& ri = v.items[list[di - runLen + k].index];
                if (whole && !subs.empty()) {
                    std::pair<uint32_t, uint32_t> bones{0, 0};
                    int64_t uploaded = -1;
                    for (const SubmeshRange& sm : subs) {
                        if (!sm.indexCount) continue;
                        const int64_t mapKey = int64_t(sm.boneMapOffset) | (int64_t(sm.boneMapCount) << 32);
                        if (mapKey != uploaded) { bones = appendBones(ri, &sm); uploaded = mapKey; }
                        Run rr = r;
                        const MaterialHandle rm = sm.material.valid() ? sm.material : ri.material;
                        const Material* rmat = rm.valid() ? materials.getMaterial(rm) : nullptr;
                        rr.doubleSided = it.mesh->doubleSided || (rmat && rmat->doubleSided);
                        rr.firstIndex = sm.indexOffset;
                        rr.indexCount = sm.indexCount;
                        rr.firstEntry = uint32_t(m_drawData.size() / kDrawWords);
                        rr.instances = 1;
                        appendDraw(ri, slotFor(rm), bones, vb.buffer.index, vb.flags);
                        m_runs.push_back(rr);
                        ++m_stats.skinnedDraws;
                    }
                } else {
                    Run rr = r;
                    rr.firstEntry = uint32_t(m_drawData.size() / kDrawWords);
                    rr.instances = 1;
                    appendDraw(ri, slot, appendBones(ri, sub), vb.buffer.index, vb.flags);
                    m_runs.push_back(rr);
                    ++m_stats.skinnedDraws;
                }
                ++m_stats.instances;
            }
            continue;
        }
        r.firstEntry = uint32_t(m_drawData.size() / kDrawWords);
        r.instances = uint32_t(runLen);
        for (std::size_t k = 0; k < runLen; ++k)
            appendDraw(v.items[list[di - runLen + k].index], slot, {0, 0}, vb.buffer.index, vb.flags);
        m_runs.push_back(r);
        m_stats.instances += r.instances;
    }
    m_stats.runs = uint32_t(m_runs.size());
    m_stats.materials = uint32_t(m_materialData.size() / kMaterialFloats);

    // The frame's constants: the same packed lights bgfx's uniforms carry.
    const rworld::PackedLights lights = rworld::packLights(v.lights, v.ambient);
    float frame[kFrameBytes / 4] = {};
    bx::mtxMul(frame, v.view.ptr(), v.proj.ptr());
    std::memcpy(frame + 16, v.camPos.ptr(), 16);
    frame[20] = lights.ambient;
    frame[21] = float(lights.count);
    std::memcpy(frame + kLights, lights.data, sizeof(float) * 4 * lights.vec4Count());
    prepareShadow(v, lights, frame);

    // Debug lines, converted to the line layout (debug_lines.h), up to the
    // ceiling; whole lines only, the rest dropped, counted and reported once
    // a frame.
    m_lineCount = 0;
    if (m_debugDraw && !m_debugDraw->empty()) {
        const auto& verts = m_debugDraw->vertices();
        const uint32_t want = uint32_t(std::min<size_t>(verts.size(), UINT32_MAX));
        const uint32_t count = std::min(want, render::kMaxDebugLineVertices) & ~1u;
        m_stats.debugLineVertices = count;
        m_stats.debugLineVerticesDropped = want - count;
        if (count < want && m_linesReportedFrame != m_frameNo) {
            m_linesReportedFrame = m_frameNo;
            LOG_WARN("Renderer", "forward-librhi: debug lines: %u of %u vertices drawn this frame, the rest "
                     "DROPPED (past the per-frame ceiling; something is drawing without bound)", count, want);
        }
        if (count) {
            std::vector<render::LineVertex> converted(count);
            render::toLineVertices(verts.data(), count, converted.data());
            if (write(set.lines, converted.data(), uint64_t(count) * sizeof(render::LineVertex), "forward-librhi debug lines"))
                m_lineCount = count;
        }
    }

    // Never empty: an index must name a buffer even when nothing reads it.
    if (m_drawData.empty()) m_drawData.assign(kDrawWords, 0);
    if (m_materialData.empty()) m_materialData.assign(kMaterialFloats, 0.0f);
    if (m_boneData.empty()) m_boneData.assign(16, 0.0f);
    m_prepared = write(set.frame, frame, kFrameBytes, "forward-librhi frame")
                 && write(set.draws, m_drawData.data(), m_drawData.size() * 4, "forward-librhi draws")
                 && write(set.materials, m_materialData.data(), m_materialData.size() * 4, "forward-librhi materials")
                 && write(set.bones, m_boneData.data(), m_boneData.size() * 4, "forward-librhi bones");
}

bool ForwardPass::ensureTargets(uint32_t w, uint32_t h) {
    if (valid(m_hdr) && m_w == w && m_h == h) return true;
    if (valid(m_hdr)) rhiDestroyTexture(m_device, m_hdr);
    if (valid(m_depth)) rhiDestroyTexture(m_device, m_depth);
    m_hdr = m_depth = {};
    RhiTextureDesc td = desc<RhiTextureDesc>();
    td.dimension = RHI_TEXTURE_2D;
    td.width = w;
    td.height = h;
    td.format = kHdrFormat;
    td.usage = RHI_TEXTURE_USAGE_RENDER_TARGET | RHI_TEXTURE_USAGE_SAMPLED;
    td.debug_name = "forward-librhi scene HDR";
    if (rhiCreateTexture(m_device, &td, &m_hdr) != RHI_SUCCESS) m_hdr = {};
    td.format = kDepthFormat;
    td.usage = RHI_TEXTURE_USAGE_DEPTH_STENCIL;
    td.debug_name = "forward-librhi scene depth";
    if (rhiCreateTexture(m_device, &td, &m_depth) != RHI_SUCCESS) m_depth = {};
    m_w = w;
    m_h = h;
    if (!valid(m_hdr) || !valid(m_depth)) {
        LOG_ERROR("Renderer", "forward-librhi: the scene's targets could not be made: %s", rhiGetLastErrorMessage());
        m_w = m_h = 0;
        return false;
    }
    return true;
}

void ForwardPass::encode(RhiCommandList* cl, RhiTexture target, uint32_t w, uint32_t h, const float clear[4],
                         const DisplayTransform& display) {
    FrameSet& set = m_sets[m_set];
    if (!m_prepared || !ensureTargets(w, h)) { m_prepared = false; return; }
    m_prepared = false;
    const bool timing = m_tickMs > 0;
    if (timing) rhiCmdWriteTimestamp(cl, set.timestamps, 0);

    uint32_t words[kSceneWords] = {};
    words[kWordFrame] = set.frame.buffer.index;
    words[kWordDraws] = set.draws.buffer.index;
    words[kWordMaterials] = set.materials.buffer.index;
    words[kWordBones] = set.bones.buffer.index;
    // No caster: an index the shader never reads (shadowParams.x is 0).
    words[kWordShadow] = m_shadowActive ? m_shadowMap.index : m_fallbacks.white.index;
    words[kWordSampler] = m_fallbacks.linear.index;
    words[kWordLines] = m_lineCount ? set.lines.buffer.index : 0;
    auto draw = [&](const Run& r) {
        rhiCmdSetIndexBuffer(cl, r.indices, 0, r.use32 ? RHI_INDEX_UINT32 : RHI_INDEX_UINT16);
        // The draw ID is the run's first entry; its instances count from 0.
        rhiCmdDrawIndexed(cl, r.indexCount, r.instances, r.firstIndex, 0, 0, r.firstEntry);
    };

    // The shadow pass: the casters' depth from the light, the map cleared to
    // far first (so a light with no casters shadows nothing).
    if (m_shadowActive) {
        RhiTransition t{};
        t.texture = m_shadowMap;
        t.layout = RHI_LAYOUT_DEPTH_TARGET;
        t.discard = 1;
        rhiCmdTransition(cl, &t, 1);
        RhiRenderingDesc rd = desc<RhiRenderingDesc>();
        rd.depth = m_shadowMap;
        rd.depth_load = RHI_LOAD_CLEAR;
        rd.clear_depth = 1.0f;
        rd.depth_store = RHI_STORE_STORE;
        rd.width = rd.height = m_shadowMapSize;
        rhiCmdBeginRendering(cl, &rd);
        rhiCmdSetPipeline(cl, m_shadow);
        rhiCmdSetRootConstants(cl, 1, words, kSceneWords);
        for (const Run& r : m_shadowRuns) { draw(r); ++m_stats.shadowDrawCalls; }
        rhiCmdEndRendering(cl);
        t.layout = RHI_LAYOUT_SHADER_READ;
        t.discard = 0;
        rhiCmdTransition(cl, &t, 1);
    }

    // The opaque pass: the HDR target cleared to the camera's colour, decoded
    // to linear as bgfx's clear is (clear_colour.h), and the depth to far.
    auto decode = [](float c) { return c <= 0.04045f ? c / 12.92f : std::pow((c + 0.055f) / 1.055f, 2.4f); };
    RhiTransition into[2] = {};
    into[0].texture = m_hdr;
    into[0].layout = RHI_LAYOUT_COLOR_TARGET;
    into[0].discard = 1;
    into[1].texture = m_depth;
    into[1].layout = RHI_LAYOUT_DEPTH_TARGET;
    into[1].discard = 1;
    rhiCmdTransition(cl, into, 2);
    RhiRenderingDesc rd = desc<RhiRenderingDesc>();
    rd.color_count = 1;
    rd.colors[0].texture = m_hdr;
    rd.colors[0].load = RHI_LOAD_CLEAR;
    rd.colors[0].store = RHI_STORE_STORE;
    rd.colors[0].clear_color[0] = decode(clear[0]);
    rd.colors[0].clear_color[1] = decode(clear[1]);
    rd.colors[0].clear_color[2] = decode(clear[2]);
    rd.colors[0].clear_color[3] = clear[3];
    rd.depth = m_depth;
    rd.depth_load = RHI_LOAD_CLEAR;
    rd.clear_depth = 1.0f;
    rd.depth_store = RHI_STORE_DISCARD;
    rd.width = w;
    rd.height = h;
    rhiCmdBeginRendering(cl, &rd);
    RhiPipeline bound{};
    for (const Run& r : m_runs) {
        const RhiPipeline p = r.doubleSided ? m_doubleSided : m_culled;
        if (p.index != bound.index || p.generation != bound.generation) {
            rhiCmdSetPipeline(cl, p);
            rhiCmdSetRootConstants(cl, 1, words, kSceneWords);
            bound = p;
        }
        draw(r);
        ++m_stats.drawCalls;
    }
    if (m_lineCount) {
        rhiCmdSetPipeline(cl, m_lines);
        rhiCmdSetRootConstants(cl, 1, words, kSceneWords);
        rhiCmdDraw(cl, m_lineCount, 1, 0, 0, 0);
    }
    rhiCmdEndRendering(cl);
    RhiTransition read{};
    read.texture = m_hdr;
    read.layout = RHI_LAYOUT_SHADER_READ;
    rhiCmdTransition(cl, &read, 1);

    // The output pass (output.slang): what this view's camera asked for. A
    // grade is not applied to an extended-range image (its domain is
    // display-referred sRGB), and that is said once, as bgfx and wgpu say it.
    const bool extended = display.output.encoding != display::OutputEncoding::SdrSrgb;
    const bool haveLut = lutFor(cl, display);
    const bool useLut = haveLut && !extended;
    if (haveLut && extended && !m_warnedLutOnHdr) {
        m_warnedLutOnHdr = true;
        LOG_WARN("Renderer", "forward-librhi: a grading LUT is set on an HDR output — skipped: a .cube is "
                 "authored for display-referred sRGB [0,1] (reported once)");
    }
    float params[16] = {display.exposure, display.toneMapper == display::ToneMapper::PbrNeutral ? 1.0f : 0.0f,
                        useLut ? 1.0f : 0.0f, useLut ? float(display.lut->size) : 2.0f,
                        0, 0, 0, 0,  1, 1, 1, 0,
                        extended ? 1.0f : 0.0f, display.output.headroom, display.output.unitScale, 0};
    if (useLut)
        for (int c = 0; c < 3; ++c) {
            params[4 + c] = display.lut->domainMin[c];
            params[8 + c] = 1.0f / (display.lut->domainMax[c] - display.lut->domainMin[c]);
        }
    if (!write(set.display, params, kDisplayBytes, "forward-librhi display")) return;
    // The end mark is the output pass's start, as wgpu's: the shadow and
    // opaque passes.
    if (timing) {
        rhiCmdWriteTimestamp(cl, set.timestamps, 1);
        set.timed = true;
    }
    RhiTransition toTarget{};
    toTarget.texture = target;
    toTarget.layout = RHI_LAYOUT_COLOR_TARGET;
    toTarget.discard = 1;
    rhiCmdTransition(cl, &toTarget, 1);
    RhiRenderingDesc od = desc<RhiRenderingDesc>();
    od.color_count = 1;
    od.colors[0].texture = target;
    od.colors[0].load = RHI_LOAD_CLEAR;   // every pixel is written: nothing to load
    od.colors[0].store = RHI_STORE_STORE;
    od.width = w;
    od.height = h;
    rhiCmdBeginRendering(cl, &od);
    rhiCmdSetPipeline(cl, m_output);
    const uint32_t out[5] = {m_hdr.index, m_point.index, (useLut ? m_lut : m_noLut).index, m_lutSampler.index,
                             set.display.buffer.index};
    rhiCmdSetRootConstants(cl, 1, out, 5);
    rhiCmdDraw(cl, 3, 1, 0, 0, 0);
    rhiCmdEndRendering(cl);
}

// The LUT as a 3D RGBA16F texture, uploaded in this frame's list before the
// output pass reads it: staged in upload memory, rows 256 bytes apart (any
// backend's pitch), slices a slice's rows apart. Kept while it stays set.
bool ForwardPass::lutFor(RhiCommandList* cl, const DisplayTransform& display) {
    if (display.lut == m_lutSource) return valid(m_lut);
    m_lutSource = display.lut;
    // librhi destroys each once the GPU is done with the frames that used it.
    if (valid(m_lut)) rhiDestroyTexture(m_device, m_lut);
    if (valid(m_lutStaging)) rhiDestroyBuffer(m_device, m_lutStaging);
    m_lut = {};
    m_lutStaging = {};
    const CubeLut* lut = display.lut.get();
    if (!lut) return false;
    const uint32_t n = lut->size;
    if (n < 2 || lut->rgb.size() < size_t(n) * n * n * 3) return false;
    const uint32_t pitch = (n * 8 + 255) & ~255u;
    RhiBufferDesc bd = desc<RhiBufferDesc>();
    bd.usage = RHI_BUFFER_USAGE_COPY_SRC;
    bd.size = uint64_t(pitch) * n * n;
    bd.memory = RHI_MEMORY_UPLOAD;
    bd.debug_name = "forward-librhi grading LUT upload";
    RhiTextureDesc td = desc<RhiTextureDesc>();
    td.dimension = RHI_TEXTURE_3D;
    td.format = kHdrFormat;
    td.width = td.height = td.depth_or_layers = n;
    td.usage = RHI_TEXTURE_USAGE_SAMPLED | RHI_TEXTURE_USAGE_COPY_DST;
    td.debug_name = "forward-librhi grading LUT";
    void* mapped = nullptr;
    if (rhiCreateBuffer(m_device, &bd, &m_lutStaging) != RHI_SUCCESS
        || !(mapped = rhiMapBuffer(m_device, m_lutStaging)) || rhiCreateTexture(m_device, &td, &m_lut) != RHI_SUCCESS) {
        LOG_ERROR("Renderer", "forward-librhi: the grading LUT could not be uploaded: %s", rhiGetLastErrorMessage());
        if (valid(m_lutStaging)) rhiDestroyBuffer(m_device, m_lutStaging);
        m_lutStaging = {};
        m_lut = {};
        return false;
    }
    const uint16_t one = bx::halfFromFloat(1.0f);
    auto* bytes = static_cast<unsigned char*>(mapped);
    for (uint32_t z = 0; z < n; ++z)
        for (uint32_t y = 0; y < n; ++y) {
            auto* row = reinterpret_cast<uint16_t*>(bytes + (uint64_t(z) * n + y) * pitch);
            for (uint32_t x = 0; x < n; ++x) {
                const float* rgb = &lut->rgb[((size_t(z) * n + y) * n + x) * 3];
                for (int c = 0; c < 3; ++c) row[x * 4 + c] = bx::halfFromFloat(rgb[c]);
                row[x * 4 + 3] = one;
            }
        }
    rhiFlushBuffer(m_device, m_lutStaging, 0, bd.size);
    RhiTransition t{};
    t.texture = m_lut;
    t.layout = RHI_LAYOUT_COPY_DST;
    t.discard = 1;
    rhiCmdTransition(cl, &t, 1);
    RhiTextureRegion region = desc<RhiTextureRegion>();
    region.width = region.height = region.depth = n;
    region.layer_count = 1;
    rhiCmdCopyBufferToTexture(cl, m_lut, &region, m_lutStaging, 0, pitch);
    t.layout = RHI_LAYOUT_SHADER_READ;
    t.discard = 0;
    rhiCmdTransition(cl, &t, 1);
    return true;
}

void ForwardPass::submitted(RhiTimelineValue done) { m_sets[m_set].done = done; }

} // namespace librhifwd
