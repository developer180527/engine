#pragma once
// ── librhifwd::ForwardPass — the forward pipeline's passes on librhi (WO-090) ─
//
// The shadow, opaque and output passes, drawing a RenderView (SceneExtractor's,
// the one bgfx's and wgpu's pipelines draw) with the same cull, sort, submesh
// expansion, packed lights and shadow set-up as wgpu's (wgpu_forward.h). What
// differs is librhi's: nothing is bound.
//
//   * per-draw data is ONE buffer of entries (model matrix, material, bones,
//     and the mesh: its vertex buffer's bindless index and cooked flags),
//     read by the DRAW ID, which is the first entry of a run; an instance's
//     entry is that plus its instance (G4). A run of draws sharing mesh,
//     material and range is one instanced draw. No draw sets a uniform, so
//     nothing caps the frame's draws.
//   * the vertices are pulled (librhi.mesh), so one pipeline draws every
//     vertex layout, skinned or not: two pipelines in all (back faces culled,
//     or not), where wgpu makes one per layout.
//   * a material's parameters and its textures' bindless indices are entries
//     of a buffer: no bind group per material.
//   * the frame's buffers are upload memory written in place, one set per
//     frame in flight, each waited for before it is written again.
//   * one directional light casts (world/shadow_setup.h): its casters into a
//     depth map made the first time a light casts (WO-050), read 3 x 3.
//   * the output pass is output_pass.slang's, as bgfx's and wgpu's, with the
//     grading LUT (a 3D RGBA16F texture per CubeLut, uploaded in the frame's
//     list and kept while it is set); skipped, and said once, on an
//     extended-range output.
//   * the engine's debug lines (core/debug_draw.h), pulled from a buffer of
//     the frame's, drawn into the HDR target after the opaque draws,
//     depth-tested (shaders/librhi/lines.slang), up to
//     render::kMaxDebugLineVertices a frame; the rest dropped and counted.
//
// Not yet: a material's own shader (drawn with the standard one, said once,
// as wgpu does).
//
// Main thread: prepare() then encode(), once per frame.
#include <cstdint>
#include <memory>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include <rhi/rhi.h>

#include "render/display_settings.h"
#include "render/render_pipeline.h"
#include "render/world/light_packing.h"
#include "render/world/visibility.h"

class MaterialRegistry;
class TextureRegistry;
struct CubeLut;
namespace dbg { class DebugDraw; }

namespace librhifwd {

// What a material's missing textures get, and the sampler every one gets.
struct Fallbacks {
    RhiTexture white{}, flatNormal{};
    RhiSampler linear{};
};

// One frame's counts, as wgpufwd::Stats, for tests and the comparison.
struct Stats {
    uint32_t considered = 0, culled = 0;
    uint32_t drawCalls = 0;          // GPU draws recorded
    uint32_t instances = 0;          // items drawn (an instanced draw counts each)
    uint32_t runs = 0;
    uint32_t materials = 0;          // material entries written this frame
    uint32_t skinnedDraws = 0, bonesUploaded = 0;
    uint32_t skippedForeign = 0;     // a mesh whose buffers are not librhi's
    uint32_t debugLineVertices = 0, debugLineVerticesDropped = 0;
    bool shadowed = false;
    uint32_t shadowConsidered = 0, shadowCulled = 0;
    uint32_t shadowDrawCalls = 0, shadowInstances = 0;
};

class ForwardPass {
public:
    // False with `why`: a pipeline librhi refused, or a target it could not make.
    bool init(RhiDevice* device, RhiFormat targetFormat, const Fallbacks& fallbacks, std::string& why);
    // After the GPU is idle.
    void release();

    // Culls, sorts and packs `v` into this frame's buffers; the draws are
    // recorded by the next encode(). The view's spans are not kept.
    void prepare(const RenderView& v, const MaterialRegistry& materials, const TextureRegistry& textures);
    bool prepared() const { return m_prepared; }

    // The shadow map's edge (project.json's graphics.shadowResolution): a map
    // already made is remade at the new size when next needed.
    // The engine's debug lines, drawn each frame while set (null: none).
    void setDebugDraw(const dbg::DebugDraw* dd) { m_debugDraw = dd; }

    void setShadowResolution(uint32_t px) { m_shadowSize = px < 256 ? 256 : px > 8192 ? 8192 : px; }
    uint64_t shadowMapBytes() const { return m_shadowMapSize ? uint64_t(m_shadowMapSize) * m_shadowMapSize * 4 : 0; }

    // Records the shadow and opaque passes into the HDR target (made at
    // w x h), cleared to `clear` (sRGB, decoded as bgfx's clear is), then the
    // output pass onto `target`, which it transitions itself. Ends the
    // prepared frame.
    void encode(RhiCommandList* cl, RhiTexture target, uint32_t w, uint32_t h, const float clear[4],
                const DisplayTransform& display);
    // The submission that holds what encode() recorded: its frame's buffers
    // are not written again until the GPU has passed it.
    void submitted(RhiTimelineValue done);

    // GPU time from the first pass's start to the output pass's start (the
    // shadow and opaque passes, as wgpu measures), read once that frame's
    // submission is done; negative before any is, or without timestamps.
    double gpuTimeMs() const { return m_gpuMs; }

    const Stats& stats() const { return m_stats; }

private:
    struct Run {
        RhiBuffer indices{};
        bool use32 = true, doubleSided = false;
        uint32_t firstIndex = 0, indexCount = 0, firstEntry = 0, instances = 0;
    };
    // A frame in flight's buffers: upload memory, persistently mapped.
    struct Buffer { RhiBuffer buffer{}; uint64_t capacity = 0; void* mapped = nullptr; };
    struct FrameSet {
        Buffer frame, display, draws, materials, bones, lines;
        RhiTimelineValue done = 0;
        bool timed = false;
        // Its own: librhi reads a heap only once every submission writing
        // it is done, so a heap shared by the frames in flight never is.
        RhiTimestampHeap timestamps{};
    };

    std::pair<uint32_t, uint32_t> appendBones(const RenderItem& it, const SubmeshRange* range);
    void appendDraw(const RenderItem& it, uint32_t material, std::pair<uint32_t, uint32_t> bones,
                    uint32_t vertexBuffer, uint32_t vertexFlags);
    void prepareShadow(const RenderView& v, const rworld::PackedLights& lights, float* frame);
    bool ensureShadowMap();
    bool ensureTargets(uint32_t w, uint32_t h);
    // The LUT `display` names, uploaded in `cl` when it changed; false: none.
    bool lutFor(RhiCommandList* cl, const DisplayTransform& display);
    bool write(Buffer& b, const void* data, uint64_t bytes, const char* label);
    void releaseBuffer(Buffer& b);

    RhiDevice* m_device = nullptr;
    RhiFormat m_targetFormat = RHI_FORMAT_UNKNOWN;
    Fallbacks m_fallbacks;
    RhiPipeline m_culled{}, m_doubleSided{}, m_shadow{}, m_output{}, m_lines{};
    RhiSampler m_point{}, m_lutSampler{};
    std::shared_ptr<const CubeLut> m_lutSource;   // the LUT m_lut holds, kept while it stays set
    RhiTexture m_lut{};
    RhiBuffer m_lutStaging{};           // its upload, freed with the next (the GPU done with it)
    const dbg::DebugDraw* m_debugDraw = nullptr;
    uint32_t m_lineCount = 0;           // vertices this frame
    uint64_t m_frameNo = 0, m_linesReportedFrame = ~0ull;
    RhiTexture m_noLut{};               // the output pass's LUT while none is applied: never sampled

    uint32_t m_shadowSize = 2048, m_shadowMapSize = 0;
    RhiTexture m_shadowMap{};
    bool m_shadowActive = false;
    std::vector<Run> m_shadowRuns;
    rworld::VisibleSet m_shadowVisible;

    RhiTexture m_hdr{}, m_depth{};
    uint32_t m_w = 0, m_h = 0;

    static constexpr uint32_t kFramesInFlight = 3;
    FrameSet m_sets[kFramesInFlight];
    uint32_t m_set = 0;                 // the set prepare() wrote
    double m_tickMs = 0.0;              // 0: no timestamps on this device
    double m_gpuMs = -1.0;

    // Reused across frames for their capacity.
    rworld::VisibleSet m_visible;
    std::vector<rworld::VisibleDraw> m_expanded, m_scratch;
    std::vector<Run> m_runs;
    std::vector<uint32_t> m_drawData;   // entries of kDrawWords
    std::vector<float> m_materialData;  // entries of kMaterialFloats (the indices as their bits)
    std::vector<float> m_boneData;
    std::vector<float> m_boneScratch;
    std::unordered_map<uint32_t, uint32_t> m_materialSlot;   // material id -> entry, this frame
    rworld::ParallelForFn m_parallel;

    Stats m_stats;
    bool m_prepared = false;
    bool m_warnedForeign = false, m_warnedShader = false, m_warnedLutOnHdr = false;
};

} // namespace librhifwd
