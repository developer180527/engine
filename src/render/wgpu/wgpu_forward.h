#pragma once
// ── wgpufwd::ForwardPass — the forward pipeline's passes on wgpu (WO-146) ───
//
// The opaque pass and the output pass, drawing a RenderView (SceneExtractor's,
// the same one bgfx's pipeline draws) with the same cull, sort, submesh
// expansion and packed lights. Only recording differs from bgfx's:
//
//   * per-draw data is ONE storage buffer of model matrices and material
//     indices, read by the instance index (G4). A run of draws sharing mesh,
//     material and range is one instanced draw whose firstInstance is its
//     first entry. No draw sets a uniform, so no scratch buffer caps the
//     frame's draws (bgfx's 4 096).
//   * a material's parameters are entries of a storage buffer, its textures
//     one bind group, kept across frames while the views it holds stay.
//   * the scene is drawn into a linear HDR target with a depth buffer, then
//     exposed, tone mapped and sRGB-encoded onto the frame (output.slang).
//
//   * one directional light casts (world/shadow_setup.h, bgfx's light and
//     matrices): its casters, culled against the light and sorted, are
//     instanced runs from the same per-draw buffer into a depth map made the
//     first time a light casts (WO-050), read by the opaque pass 3 x 3.
//
//   * skinned items: their bones (gathered per range through the mesh's bone
//     maps, skin_gather.h) are appended to one storage buffer of matrices,
//     and the draw's entry names where they start; each range is a draw.
//
//   * the output pass is output_pass.slang's, bgfx's too: exposure, tone map, sRGB, then the
//     grading LUT (a 3D RGBA16F texture per CubeLut, kept while it is set);
//     or, onto an extended-range surface, tone mapped to the display's peak
//     and written linear.
//
//   * the engine's debug lines (core/debug_draw.h) are drawn into the HDR
//     target after the opaque draws, depth-tested (lines.slang), up to
//     render::kMaxDebugLineVertices a frame; the rest dropped and counted.
//
// Not yet: a material's own shader (drawn with the standard one, reported
// once; bgfx's fallback).
//
// Main thread: prepare() then encode(), once per frame.
#include <cstdint>
#include <atomic>
#include <memory>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include <webgpu.h>

#include "render/display_settings.h"
#include "render/render_pipeline.h"
#include "render/world/light_packing.h"
#include "render/world/visibility.h"

class MaterialRegistry;
namespace dbg { class DebugDraw; }
struct CubeLut;
class TextureRegistry;

namespace wgpufwd {

// What a material's missing textures get, and the sampler every one gets.
struct Fallbacks {
    WGPUTextureView white = nullptr, flatNormal = nullptr;
    WGPUSampler linear = nullptr;
};

// One frame's counts, for tests and the submit counters the comparison item
// sets beside bgfx's.
struct Stats {
    uint32_t considered = 0, culled = 0;
    uint32_t drawCalls = 0;          // GPU draws recorded
    uint32_t instances = 0;          // items drawn (an instanced draw counts each)
    uint32_t runs = 0;               // draw runs: drawCalls when nothing is skipped
    uint32_t materials = 0;          // material entries written this frame
    uint32_t skinnedDraws = 0, bonesUploaded = 0;
    uint32_t debugLineVertices = 0, debugLineVerticesDropped = 0;
    uint32_t skippedForeign = 0;     // a mesh whose buffers are not this device's
    // The shadow pass: whether a light cast, its casters and draws.
    bool shadowed = false;
    uint32_t shadowConsidered = 0, shadowCulled = 0;
    uint32_t shadowDrawCalls = 0, shadowInstances = 0;
};

class ForwardPass {
public:
    // False with `why`: a shader or a pipeline wgpu refused.
    bool init(WGPUDevice device, WGPUQueue queue, WGPUTextureFormat targetFormat,
              const Fallbacks& fallbacks, std::string& why);
    void release();

    // Culls, sorts and packs `v`: the per-draw and material data are written
    // to the queue, the draws recorded by the next encode(). The view's spans
    // are not kept.
    void prepare(const RenderView& v, const MaterialRegistry& materials,
                 const TextureRegistry& textures);
    bool prepared() const { return m_prepared; }

    // GPU time, where the device has timestamp queries: from the first pass's
    // start to the output pass's start (the shadow and opaque passes; Metal
    // samples an end-of-pass write late), read a frame or two later. `period` is
    // nanoseconds a tick (wgpuQueueGetTimestampPeriod).
    void enableTimestamps(float period);
    // After the frame's commands are submitted: asks for the time they hold.
    void afterSubmit();
    // The last frame measured, in milliseconds; negative before any is.
    double gpuTimeMs() const { return m_gpuMs; }

    // The engine's debug lines, drawn each frame while set (null: none).
    void setDebugDraw(const dbg::DebugDraw* dd) { m_debugDraw = dd; }

    // The shadow map's edge (project.json's graphics.shadowResolution), as
    // bgfx's: a map already made is remade at the new size when next needed.
    void setShadowResolution(uint32_t px) { m_shadowSize = px < 256 ? 256 : px > 8192 ? 8192 : px; }
    // Bytes the shadow map holds: 0 until a light casts.
    uint64_t shadowMapBytes() const { return m_shadowMap ? uint64_t(m_shadowMapSize) * m_shadowMapSize * 4 : 0; }

    // Records the opaque pass into the HDR target (made at w x h) cleared to
    // `clear` (sRGB, decoded as bgfx's clear is), then the output pass onto
    // `target`. Ends the prepared frame.
    void encode(WGPUCommandEncoder enc, WGPUTextureView target, uint32_t w, uint32_t h,
                const float clear[4], const DisplayTransform& display);

    const Stats& stats() const { return m_stats; }

private:
    struct Run {
        WGPUBuffer vertices = nullptr, indices = nullptr;
        uint32_t flags = 0;
        bool use32 = true, doubleSided = false, skinned = false;
        WGPUBindGroup group = nullptr;   // the material's textures
        uint32_t firstIndex = 0, indexCount = 0, firstInstance = 0, instances = 0;
    };
    struct MaterialEntry {             // a material's bind group, kept while its views stay
        WGPUTextureView base = nullptr, normal = nullptr;
        WGPUBindGroup group = nullptr;
        uint64_t usedFrame = 0;
    };
    struct PipelineKey {
        uint32_t flags; bool doubleSided, skinned;
        bool operator==(const PipelineKey& o) const {
            return flags == o.flags && doubleSided == o.doubleSided && skinned == o.skinned;
        }
    };
    struct PipelineHash {
        size_t operator()(const PipelineKey& k) const { return (size_t(k.flags) << 2) | (k.doubleSided << 1) | k.skinned; }
    };

    WGPURenderPipeline pipelineFor(uint32_t flags, bool doubleSided, bool skinned);
    WGPURenderPipeline shadowPipelineFor(uint32_t flags, bool skinned);
    // An item's bones for one range (its bone map, or the palette as it is),
    // appended to the frame's bone data: {base, count}.
    std::pair<uint32_t, uint32_t> appendBones(const RenderItem& it, const SubmeshRange* range);
    void appendDraw(const RenderItem& it, uint32_t material, std::pair<uint32_t, uint32_t> bones);
    bool ensureShadowMap();
    void prepareShadow(const RenderView& v, const rworld::PackedLights& lights, float* frame);
    WGPUBindGroup materialGroup(uint32_t key, WGPUTextureView base, WGPUTextureView normal);
    bool ensureTargets(uint32_t w, uint32_t h);
    void write(WGPUBuffer& buf, uint64_t& capacity, WGPUBufferUsage usage, const void* data,
               uint64_t bytes, const char* label);

    WGPUDevice m_device = nullptr;
    WGPUQueue m_queue = nullptr;
    WGPUTextureFormat m_targetFormat = WGPUTextureFormat_Undefined;
    Fallbacks m_fallbacks;

    WGPUShaderModule m_standard = nullptr, m_output = nullptr;
    WGPUBindGroupLayout m_frameLayout = nullptr, m_materialLayout = nullptr, m_outputLayout = nullptr;
    WGPUBindGroupLayout m_shadowLayout = nullptr;
    WGPUPipelineLayout m_sceneLayout = nullptr, m_outputPipelineLayout = nullptr, m_casterLayout = nullptr;
    std::unordered_map<PipelineKey, WGPURenderPipeline, PipelineHash> m_pipelines;
    std::unordered_map<uint32_t, WGPURenderPipeline> m_shadowPipelines;   // by vertex flags, skinned at bit 16

    // The shadow map: made when a light first casts, kept after (WO-050);
    // until then group 2 holds a 1 x 1 stand-in the shader never reads.
    uint32_t m_shadowSize = 2048, m_shadowMapSize = 0;
    WGPUTexture m_shadowMap = nullptr, m_noShadow = nullptr;
    WGPUTextureView m_shadowView = nullptr, m_noShadowView = nullptr;
    WGPUBindGroup m_shadowGroup = nullptr;
    std::vector<Run> m_shadowRuns;
    rworld::VisibleSet m_shadowVisible;
    bool m_shadowActive = false;
    WGPURenderPipeline m_outputPipeline = nullptr;
    WGPUShaderModule m_lines = nullptr;
    WGPUBindGroupLayout m_linesGroupLayout = nullptr;
    WGPUPipelineLayout m_linesLayout = nullptr;
    WGPUBindGroup m_lineGroup = nullptr;
    WGPURenderPipeline m_linePipeline = nullptr;
    WGPUBuffer m_lineVertices = nullptr;
    uint64_t m_lineCap = 0;
    uint32_t m_lineCount = 0;          // vertices this frame
    const dbg::DebugDraw* m_debugDraw = nullptr;
    uint64_t m_linesReportedFrame = ~0ull;
    WGPUQuerySet m_queries = nullptr;
    WGPUBuffer m_queryResolve = nullptr, m_queryRead = nullptr;
    float m_tickNs = 1.0f;
    bool m_queryCopied = false, m_queryMapping = false;
    std::atomic<int> m_queryStatus{0};   // 0 waiting, 1 mapped, -1 failed
    double m_gpuMs = -1.0;
    void readTimestamps();

    WGPUBuffer m_frame = nullptr, m_display = nullptr, m_defaults = nullptr;
    WGPUBuffer m_draws = nullptr, m_materials = nullptr, m_bones = nullptr;
    uint64_t m_drawsCap = 0, m_materialsCap = 0, m_bonesCap = 0;
    WGPUBindGroup m_frameGroup = nullptr;      // remade when a buffer grows
    WGPUSampler m_point = nullptr;

    WGPUTexture m_hdr = nullptr, m_depth = nullptr;
    WGPUTextureView m_hdrView = nullptr, m_depthView = nullptr;
    WGPUBindGroup m_outputGroup = nullptr;
    WGPUTextureView m_outputLutView = nullptr;   // the LUT m_outputGroup holds
    struct Lut { std::shared_ptr<const CubeLut> source; WGPUTexture texture = nullptr; WGPUTextureView view = nullptr; };
    Lut m_identityLut, m_lut;                    // the one set last: kept while it stays set
    WGPUSampler m_lutSampler = nullptr;
    Lut uploadLut(const CubeLut& lut);
    uint32_t m_w = 0, m_h = 0;

    std::unordered_map<uint32_t, MaterialEntry> m_materialGroups;   // by material id
    WGPUBindGroup m_defaultGroup = nullptr;   // no material: the fallbacks

    // Reused across frames for their capacity.
    rworld::VisibleSet m_visible;
    std::vector<rworld::VisibleDraw> m_expanded, m_scratch;
    std::vector<Run> m_runs;
    std::vector<float> m_drawData;
    std::vector<float> m_materialData;
    std::vector<float> m_boneData;
    std::vector<float> m_boneScratch;   // skin::kDrawBones matrices
    std::unordered_map<uint32_t, uint32_t> m_materialSlot;   // material id -> entry, this frame
    rworld::ParallelForFn m_parallel;

    Stats m_stats;
    bool m_prepared = false;
    uint64_t m_frameNo = 0;
    bool m_warnedForeign = false, m_warnedShader = false, m_warnedLutOnHdr = false;
};

} // namespace wgpufwd
