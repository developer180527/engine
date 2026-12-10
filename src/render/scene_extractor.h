#pragma once
// ── SceneExtractor — the ECS world as a RenderView, for any renderer ────────
//
// Extraction reads the world (MeshRenderer, Transform, lights, LOD chains,
// skin palettes, submitted draws) into a RenderView: every renderable with
// its model matrix and cull stream, every light. It names no graphics API, and
// it was a member of bgfx's Renderer until the wgpu renderer needed the same
// view (WO-146): each renderer now owns one, so what is drawn, at which LOD,
// with which lights, is decided in one place and only recording differs.
//
// Main thread, except the parentless items, which are extracted in parallel
// on the job pool (a chunk is contiguous component data, no ECS handle).
// submit() may be called from any thread (kits submit from jobs).
#include <atomic>
#include <memory>
#include <mutex>
#include <unordered_map>
#include <vector>

#include <flecs.h>

#include "animation/skeleton_registry.h"
#include "components/light.h"
#include "components/lod_mesh.h"         // optional query term in extraction
#include "components/mesh_renderer.h"
#include "components/prev_transform.h"  // optional query term in extraction
#include "components/skinned_mesh.h"
#include "components/world_query_cache.h"
#include "core/transform.h"
#include "render/render_pipeline.h"      // RenderView, RenderItem, LightItem
#include "render/renderer_interface.h"   // LodCensus
#include "render/retained_input.h"       // the retained scene's input (WO-072)
#include "render/world/cull_stream.h"
#include "render/world/render_scene.h"

class AssetRegistry;

class SceneExtractor {
public:
    // The editor world (its queries are built once) and the registries the
    // items resolve against. `skeletons` may be null: no skinning. Reads
    // ENGINE_RENDER_TABLE / ENGINE_RENDER_TABLE_DIFF (the retained scene).
    void attach(flecs::world& editorWorld, AssetRegistry& assets, SkeletonRegistry* skeletons);

    // The view of `world` from this camera: items, cull streams, lights,
    // ambient. Target and view id are the caller's to fill. Valid until the
    // next build(): the spans point into this extractor.
    RenderView build(flecs::world& world, const float view[16], const float proj[16]);

    // Fixed-timestep interpolation: PrevTransform -> Transform by alpha.
    void setSimAlpha(float a) { m_simAlpha = a; }

    // Geometry a system submits for this frame (IRenderer::submitDraw); every
    // view built this frame sees it. Any thread. Capped: past the cap it is
    // dropped and counted, reported once per frame.
    void submit(MeshHandle mesh, MaterialHandle material, const float model[16]);
    uint32_t submittedCount() const;
    uint32_t droppedCount() const;
    // The frame is over: submissions cleared, the retained scene's clock moves.
    void endFrame();
    uint64_t frameNo() const { return m_frameNo; }

    // Per-world query caches and the play world's retained scene, dropped when
    // the play world goes (IRenderer::resetWorldCaches).
    void resetWorldCaches();
    // The last view's LOD census.
    LodCensus lodCensus() const;
    flecs::world* editorWorld() const { return m_editorWorld; }

    // For tests and tools: the retained scene of `world`, or null when the
    // table is off or the world has not been drawn yet.
    const rworld::RenderScene* renderScene(const flecs::world& world) const {
        auto it = m_scenes.find(&world);
        return it == m_scenes.end() ? nullptr : it->second.scene.get();
    }
    // Rows the last apply of `world` wrote, and whether it rewrote them all.
    uint64_t retainedRowsWritten(const flecs::world& world) const {
        auto it = m_scenes.find(&world);
        return it == m_scenes.end() ? 0 : it->second.rowsWritten;
    }
    bool retainedFullRewrite(const flecs::world& world) const {
        auto it = m_scenes.find(&world);
        return it != m_scenes.end() && it->second.full;
    }
    void setRetainedTable(bool on, bool diff = false) { m_tableOn = on || diff; m_tableDiff = diff; }

    // The retained render list (below). On unless ENGINE_RENDER_LIST=0; off,
    // every view is extracted from the queries and no change stream is made.
    void setRetainedList(bool on) { m_listOn = on; }
    // For tests: whether the last first-view of `world` kept its list, and how
    // many items it computed again (every item when it was built).
    struct ListStats { bool kept = false; uint32_t computed = 0; uint32_t items = 0; };
    ListStats listStats(const flecs::world& world) const {
        auto it = m_lists.find(&world);
        if (it == m_lists.end()) return {};
        return { it->second.kept, it->second.computed, it->second.sceneCount };
    }

private:
    flecs::world*     m_editorWorld = nullptr;
    AssetRegistry*    m_assets      = nullptr;
    SkeletonRegistry* m_skeletons   = nullptr;
    float             m_simAlpha    = 1.0f;

    // ── Extraction queries: the shape here IS the optimisation ──────────────
    // Renderable items are matched by TWO queries partitioned on whether the
    // entity has a ChildOf parent, and PrevTransform is an OPTIONAL term (the
    // pointer) rather than a lookup. Both exist for one measured reason: over
    // 20 000 objects, extraction cost 15.2 ms and almost none of it was
    // arithmetic — it was per-entity component lookups asking questions the
    // query engine already knows the answer to per archetype.
    //
    //   ~2.2 ms  target(ChildOf) + is_alive() + has<Transform>(), to learn
    //            "no parent" for every entity in a flat scene
    //   ~1.5 ms  try_get<Transform>, for what the query just handed us
    //   ~6.3 ms  try_get<PrevTransform> plus the interpolation
    //   ~1.4 ms  try_get<SkinnedMesh>, also now an optional term
    //
    // So: the parentless set (the overwhelming majority of scene content) takes
    // a path that never asks about parents, and nothing re-looks-up a component
    // the iteration already has. Together the two queries cover exactly what the
    // single query did — a parented entity still gets its full ancestor walk.
    //
    // LodMesh joined the list for the same reason and at the same price: LOD chains
    // are authored on a MINORITY of entities, so an archetype either has one or it
    // does not, and the loop pays a null check per chunk rather than a lookup per
    // entity. An LOD system that cost every non-LOD entity anything would be a
    // regression on the scenes that are already the bottleneck.
    using ItemQuery = flecs::query<const Transform, const MeshRenderer,
                                   const PrevTransform*, const SkinnedMesh*,
                                   const LodMesh*>;
    ItemQuery m_itemQuery;      // editor, parentless
    ItemQuery m_childItemQuery; // editor, parented
    flecs::query<const Transform, const Light> m_lightQuery;     // editor world
    WorldQueryCache<const Transform, const MeshRenderer, const PrevTransform*,
                    const SkinnedMesh*, const LodMesh*> m_gameItemQuery;
    WorldQueryCache<const Transform, const MeshRenderer, const PrevTransform*,
                    const SkinnedMesh*, const LodMesh*> m_gameChildItemQuery;
    WorldQueryCache<const Transform, const Light> m_gameLightQuery;  // sim world
    // Externally submitted geometry for this frame — see submitDraw().
    // Guarded by m_externalMtx: submitters may be job threads, while buildView
    // and endFrame read/clear on the main thread.
    struct ExternalDraw { MeshHandle mesh; MaterialHandle material; Mat4 model; };
    // Well under kMaxDrawsPerFrame (4096), which these draws also count against —
    // an external submitter must not be able to starve the scene of its own draw
    // budget, so it gets a quarter of it and no more.
    static constexpr std::size_t kMaxExternalDraws = 1024;
    mutable std::mutex        m_externalMtx;
    std::vector<ExternalDraw> m_externalDraws;
    uint32_t                  m_externalDropped = 0;
    bool                      m_warnedExternalCeiling = false;
    std::vector<LightItem>  m_lights;

    // ── Parallel extraction scratch ─────────────────────────────────────────
    // One archetype's component arrays, sliced to a job-sized range. Extraction
    // collects these serially (a handful of tables — cheap) and then processes
    // them on the job pool, because a chunk is CONTIGUOUS component data with no
    // ECS handle in it: that is what makes the work safe off the main thread.
    //
    // `outBegin` is assigned in table order so the output array comes out in the
    // same order a serial pass would produce — the sort key does not depend on
    // it, but a stable order means the submit counters are comparable run to run.
    // `written` is per-chunk because an item whose mesh is missing produces
    // nothing, so a chunk can write fewer items than it read.
    struct ExtractChunk {
        const flecs::entity_t* ids = nullptr;  // the archetype's entities (P3a capture)
        const Transform*     tr   = nullptr;
        const MeshRenderer*  mr   = nullptr;
        const PrevTransform* prev = nullptr;   // null: absent in this archetype
        const SkinnedMesh*   skin = nullptr;   // null: absent in this archetype
        const LodMesh*       lod  = nullptr;   // null: absent in this archetype
        uint32_t count    = 0;
        uint32_t outBegin = 0;
        uint32_t written  = 0;
        uint32_t finalBegin = 0;   // where its first item is once gaps are compacted
    };
    std::vector<ExtractChunk> m_chunks;   // reused for capacity across frames

    // ── LOD selection census ────────────────────────────────────────────────
    // How many items extraction placed at each level this frame, and how many
    // asked for a level whose mesh is missing (a broken chain, which falls back
    // to a finer level rather than dropping the item).
    //
    // Counted because LOD is the one render feature whose whole job is to be
    // invisible: if the thresholds are wrong the frame still looks right from the
    // camera that authored them and merely costs too much, or looks subtly coarse
    // and costs too little. Without a per-level count there is no way to tell
    // which — and a census that nobody can read is how the draw ceiling stayed
    // invisible on stderr for weeks.
    //
    // Written from the PARALLEL extraction loop, so these are relaxed atomics.
    // A per-chunk tally reduced afterwards would avoid the atomics, but the
    // increment happens once per LOD-bearing item, not once per item, and it is
    // a diagnostic — the honest trade is the simpler code until it measures.
    std::atomic<uint32_t> m_lodCount[rworld::kMaxLodLevels] = {};
    std::atomic<uint32_t> m_lodBroken = 0;
    // Entities per level says LOD is RUNNING. Triangles say whether it is worth
    // running — which is the exact question R20 could not answer, because
    // nothing could decimate and every level had the parent's triangle count.
    // Both are accumulated at extraction, where the level is chosen, so the
    // saving is the real one and not an estimate from cooked file sizes.
    std::atomic<uint64_t> m_lodTrisDrawn = 0;   // what the chosen levels cost
    std::atomic<uint64_t> m_lodTrisFull  = 0;   // what level 0 would have cost
    // Latched, like every other renderer log site (see render/info.md): a broken
    // chain is per-item and per-frame, so an unlatched warning would fire tens of
    // thousands of times and cost more than the thing it reports. The count above
    // is how you learn the scale; this is how you learn it happened at all.
    std::atomic_flag m_warnedLodBroken = ATOMIC_FLAG_INIT;

    // ── The retained render list (WO-155 stage 0, docs/architecture/frame-graph.md) ──
    // Per world drawn: its items and cull streams (the sphere is built once,
    // while the model matrix is hot, instead of once per view inside each cull),
    // KEPT between frames in the item queries' table order, with the entity
    // behind each slot. On the first view of a frame, when the queries still
    // hold the same entities in the same order (one compare per table), only
    // the items that changed are computed again:
    //   * reported by the world's change streams (render/retained_input.h);
    //   * still interpolating (alpha < 1, PrevTransform != Transform);
    //   * skinned (the palette moves every frame);
    //   * parented, when an ancestor was reported, or it or an ancestor is
    //     interpolating (its matrix is the chain's).
    // Found from what was reported, not by visiting every item: an entity's
    // slot by its index, a reported ancestor's parented items by a sorted
    // table. A structural change (anything added, removed, disabled, made a
    // prefab or reparented), a mesh revision, a missing mesh, or the retained
    // TABLE on (whose diff mode needs every row captured) and the list is
    // built again from the queries, as every frame was before. LOD is per
    // view, so the list holds level 0 and each view applies LOD to the items
    // that have a chain. Valid until the next build() of the same world.
    struct RetainedList {
        std::vector<RenderItem>  items;   // [0, flatCount) parentless, then the parented; then this view's submitted draws
        rworld::CullStreamStore  cull;
        std::vector<uint64_t>    owner;   // the entity of each of [0, sceneCount)
        std::vector<uint8_t>     flag;    // per slot: kItemMoving, kItemSkinned
        std::vector<uint32_t>    slotOf;  // by entity index (its low 32 bits): its slot, or kNoSlot
        std::vector<std::pair<uint64_t, uint32_t>> under;   // (ancestor, parented slot), sorted
        std::vector<uint32_t>    underAt; // by entity index: its first entry in `under`, or kNoSlot
        std::vector<uint32_t>    moving, skinned, childLod;   // slots: computed every frame / with an LOD chain
        std::vector<uint64_t>    dirty;   // this pass's slots, one bit each: sorted and unique for free
        uint32_t flatCount  = 0;
        uint32_t sceneCount = 0;
        uint64_t frame = 0;      // the frame it was last brought up to date
        bool     valid = false;  // built, holds something, and no item was dropped
        bool     kept = false;   // the last update kept it (listStats)
        uint32_t computed = 0;   // items the last update computed
        rworld::RetainedInput input{false};   // its own streams, begun once it holds an item
    };
    static constexpr uint8_t  kItemMoving = 1, kItemSkinned = 2;
    static constexpr uint32_t kNoSlot = 0xFFFFFFFFu;
    std::vector<uint32_t> m_dirty;   // this pass's slots, reused for capacity
    bool m_listOn = true;
    std::unordered_map<const flecs::world*, RetainedList> m_lists;

    // ── The retained scene, P3a (WO-019, src/render/world/info.md) ────────────
    // One RenderScene per world drawn. On the FIRST view of a frame for a world
    // (§9.3: one apply point), extraction also captures each item's
    // view-independent row (level 0's mesh and key, before LOD) into
    // m_capture, parallel to m_items, and applies it wholesale. NOTHING READS
    // THE TABLE YET: P3a proves the lifetime and the diff while the table is a
    // mirror; P3c makes extraction read it.
    //
    // OFF unless ENGINE_RENDER_TABLE=1 (or ENGINE_RENDER_TABLE_DIFF=1, which
    // also rebuilds and diffs every applied frame and aborts on the first
    // mismatch, naming the entity and column). Off, the hot path pays one
    // branch per chunk; on, it pays the capture and one serial apply, which
    // WO-019 measures. It turns on by default when something reads it (P3c).
    bool     m_tableOn   = false;
    bool     m_tableDiff = false;
    uint64_t m_frameNo   = 1;   // advanced by endFrame(); the fence's clock
    //
    // P3b (WO-072): the table is written INCREMENTALLY, from the world's
    // change streams. render/retained_input.h decides which rows; in diff
    // mode every row is still captured, for the oracle, and only the dirty
    // ones are written, so a writer that forgot to mark shows up as a stale
    // column.
    struct RetainedWorld {
        std::unique_ptr<rworld::RenderScene> scene;
        rworld::RetainedInput input;
        uint64_t rowsWritten = 0;   // last apply: rows written (tests, the log)
        bool     full = true;       // last apply rewrote the whole table
        // Logged every 300 applies, so a run shows the table is written
        // incrementally and not rebuilt: rows written against rows held.
        uint64_t windowWritten = 0, windowRows = 0, windowFrames = 0, windowFull = 0;
    };
    std::unordered_map<const flecs::world*, RetainedWorld> m_scenes;
    std::vector<rworld::CapturedRow> m_capture;
};
