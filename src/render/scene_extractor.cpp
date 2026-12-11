// ── SceneExtractor — ECS world → RenderView, for every renderer ─────────────
//
// ONE concern: turning entities into the flat POD arrays the pipeline consumes.
// This is the only place in the renderer that knows flecs, Transform, or
// MeshRenderer exist; everything downstream sees `RenderItem`/`LightItem` spans.
//
// IT IS ALSO THE HOT PATH, and that is why it is its own translation unit. Draw
// submission stopped being the bottleneck once instancing landed — a 20 000-object
// scene submits ONE draw call — and this is what replaced it. Render.extract, at
// 20 000 objects, over four changes:
//
//   15.2 ms  start
//    9.7 ms  optional/partitioned queries instead of per-entity lookups
//    8.0 ms  Transform::getMatrix composes SRT directly (was two 4x4 multiplies)
//    6.6 ms  SkinnedMesh as an optional term too
//    1.1 ms  chunked extraction on the job pool
//
// Scaling now (shadows on, same machine):
//
//   objects   extract   cull    frame
//     1 000   0.32 ms   0.35    8.3 (vsync)
//     5 000   0.50      0.34    8.3 (vsync)
//    20 000   1.13      0.52    8.2 (vsync)
//    50 000   2.83      0.78    8.2 (vsync)
//   100 000   5.41      1.37    9.0   (~111 fps)
//
// The lesson worth carrying, because it held for all four: almost none of the cost
// was arithmetic. It was per-entity work asking questions the query engine answers
// per ARCHETYPE (try_get<PrevTransform>, try_get<SkinnedMesh>, a redundant
// try_get<Transform>, target(ChildOf) + is_alive() + has<Transform>()), plus one
// function computing 16 floats with 128 multiplies. Three of the four fixes are in
// the query DECLARATIONS (renderer.h) and in transform.h, not in this loop. The same
// pattern then fixed Sim.prevSnapshot outside this subsystem, 12.7 ms -> 0.63.
//
// Measured NOT to matter, so nobody spends a day on them again: the three registry
// lookups are ~0.17 ms and reserving m_items up front is ~0.4 ms. Hand-written SIMD
// was NOT done, and after the cull was fixed too (issues.md R16 — 3.9 ms -> 0.88)
// extraction is once again the largest phase: 5.4 ms of a 7.8 ms render path at
// 100 000 objects. It is already parallel, so what remains is not work but
// STREAMING — 100 000 RenderItems, now 128 bytes each (two write-only fields removed,
// the rest repacked; world/issues.md A3). The cull no longer reads them at all.
//
// AND THAT IS ABOUT THE END OF THE CHEAP WINS, for a reason worth carrying: this loop
// is parallel across 12 cores, so a per-item saving divides by the core count before
// it reaches frame time. Deleting two registry lookups per item — measured at 0.17 ms
// per 20 000 items back when extraction was SERIAL — bought 0.18 ms at 100 000, not
// the ~0.85 ms the old number predicts. The next real lever is therefore not a
// narrower item or fewer instructions but NOT EXTRACTING AT ALL for entities that did
// not change (incremental extraction off flecs change detection), which is a design
// change and should start with measuring how static a typical frame's item set is.
//
// EXTRACTION ALSO BUILDS THE CULL'S WORKING SET (CullStreams): the world bounding
// sphere and the material+mesh half of the sort key, written here while the model
// matrix is still in registers — two streams, an interleaved 16-byte sphere plus a
// key (the layout is measured, see world/issues.md A2.P1). Not for this file's
// benefit — it costs ~0.2 ms at 50 000 objects — but because the sphere DOES NOT
// DEPEND ON THE CAMERA and was being rebuilt once per view, so the shadow pass was
// redoing every sphere the camera pass had just computed. That duplication is what
// disappeared (Render.shadow 0.25 -> 0.09 ms at 50 k). See world/issues.md A2.P1 for
// the full before/after, including the parts that did NOT get faster.
//
// The streams are parallel to m_items and must stay that way: the compaction pass
// moves both, or the cull reads one object's bounds for another's, silently.
//
// PARALLELISM, and the two things that make it safe rather than brave:
//   * A CHUNK IS COMPONENT DATA. Extraction slices archetypes into ranges of
//     contiguous arrays and the worker body touches no flecs handle at all — that
//     is only possible because PrevTransform and SkinnedMesh became query terms.
//     The registries it reads (mesh/material/texture/skeleton) are const lookups
//     into vectors, and each chunk writes a DISJOINT slice of m_items.
//   * ONE BODY, serial or parallel. Below kExtractParallelMin, or with no job pool
//     (headless tools, tests), the same extractChunk runs in a loop. A separate
//     serial implementation would be the one every test exercises and the parallel
//     one the version that ships; they would drift, invisibly.
// Parented items stay serial: they need an entity handle to walk ancestors, and
// they are a small minority of any scene.
//
// NOT sanitizer-verified at scene scale: ASan on the windowed host runs ~13 s per
// frame here, so the 20 000-object run under it was abandoned. The evidence is that
// every submit counter is byte-identical serial vs parallel at 1 k / 5 k / 20 k /
// 50 k — and those counters depend on every matrix, since culling reads them — plus
// a debug assert on the slice arithmetic. A TSan lane over a scene this size is
// still worth having.
//
// Two properties worth not breaking:
//   * Bounds are COPIED into the item, not read through the Mesh during culling.
//     Extraction is where a Mesh pointer is legitimately live; visibility runs
//     once per view (and shadow cascades multiply that), so it scans contiguous
//     PODs instead of chasing a pointer into a GPU-resource object per item per
//     view. It also keeps rworld:: free of bgfx, which is what makes culling
//     testable at all (tests/render_world_test.cpp).
//   * Queries are CACHED per world. The editor world's two are built at init;
//     the Play snapshot world's go through WorldQueryCache, whose entries the
//     runtime must drop when that world dies (resetWorldCaches) — a query that
//     outlives its world is a crash, not a leak.
#include "render/scene_extractor.h"
#include "core/colour.h"
#include "animation/skin_palette.h"

#include <algorithm>
#include <bit>       // std::countr_zero: __builtin_ctzll is not MSVC's
#include <cassert>
#include <cmath>
#include <cstdlib>   // std::abort: the retained-table diff mode
#include <cstring>   // memmove, for the compaction pass
#include <string>
#include <limits>

#include <bx/math.h>

#include "core/logger.h"
#include "core/profiler.h"
#include "core/jobs/jobs.h"
#include "components/transform_hierarchy.h"        // getWorldMatrixLerp
#include "render/asset_registry.h"
#include "render/mesh.h"
#include "render/material.h"
#include "render/texture.h"
#include "render/world/frustum.h"        // shared frustum-plane extraction
#include "render/world/lod.h"            // screen-height LOD selection

namespace {
// Items per job. Sized so one chunk is comfortably more than the ~10 µs the job
// facade asks for (measured ~0.3 µs per item, so 512 items is ~150 µs), while
// still giving a 20 000-object scene enough chunks to spread over every core.
constexpr uint32_t kExtractGrain = 512;
// Below this, threading loses: the parallelFor round trip costs more than the
// work. MEASURED — see the scaling table in this file's header.
constexpr uint32_t kExtractParallelMin = 2048;
} // namespace

RenderView SceneExtractor::build(flecs::world& world, const float view[16],
                                 const float proj[16]) {
    ENGINE_PROFILE_SCOPE("Render.extract");
    RenderView rv;
    rv.view       = Mat4::from(view);
    rv.proj       = Mat4::from(proj);

    rv.camPos = { -(view[12]*view[0] + view[13]*view[1] + view[14]*view[2]),
                  -(view[12]*view[4] + view[13]*view[5] + view[14]*view[6]),
                  -(view[12]*view[8] + view[13]*view[9] + view[14]*view[10]),
                  1.0f };

    // Shared with the shadow pass's LIGHT frustum — see rworld::extractFrustumPlanes.
    float vp[16]; bx::mtxMul(vp, view, proj);
    rworld::extractFrustumPlanes(vp, rv.frustum);

    // Everything about an item EXCEPT its world matrix, which is the only part
    // that differs between the parentless and parented sets.
    //
    // Takes no entity — deliberately. Every component it needs arrives from the
    // query, so this reads COMPONENT DATA and nothing else. That is what makes
    // the parentless path safe to run off the main thread (see the parallel
    // extraction below); an ECS handle in here would put flecs lookups on worker
    // threads, which is a different and much harder safety argument.
    auto extractItem = [&](const MeshRenderer& mr, const SkinnedMesh* skin,
                           RenderItem& it) -> bool {
        const Mesh* mesh = m_assets->getMesh(mr.mesh);
        if (!mesh) return false;
        it.mesh = mesh;
        MaterialHandle mh = mr.materialOverride.valid()
                            ? mr.materialOverride : mesh->material;
        it.material = mh;                    // fallback for submesh ranges
        it.meshKey = mr.mesh.id;
        it.matKey  = mh.id;

        it.hasBounds = mesh->hasBounds();    // copied, not borrowed — see header
        if (it.hasBounds) {
            it.boundsCenter = mesh->boundsCenter();
            it.boundsSize   = mesh->boundsSize();
        }

        // Skinned mesh: pass the bone palette to the pipeline. Another optional
        // query term rather than a try_get — worth ~1.4 ms per frame at 20 000
        // objects, because skinned and static entities live in different
        // archetypes and the query already knows which is which.
        if (skin && skin->hasSkinMatrices && m_skeletons) {
            const Skeleton* skel = m_skeletons->get(skin->skeleton);
            // The palette is pool-owned and its address is stable for the
            // life of the slot, so handing the raw pointer to the render item
            // is still safe — the GPU upload reads it later in the frame.
            const float* palette = anim::skinPalettes().at(skin->paletteSlot);
            if (skel && palette) {
                it.boneMatrices = palette;
                // Never past the palette: its size class fits the skeleton the
                // animator last wrote it for, and the handle may have changed
                // since (WO-053). The gather gives a bone past it the identity.
                const int held = anim::SkinPalettePool::bonesAt(skin->paletteSlot);
                it.boneCount    = skel->boneCount() < held ? skel->boneCount() : held;
            }
        }
        return true;
    };

    // ── LOD: swap in a coarser mesh once the item's screen size is known ────
    //
    // Runs AFTER writeCullEntry, because the world bounding sphere it needs is
    // exactly what that call just produced — recomputing a radius here would
    // duplicate the one piece of per-item arithmetic this file works hardest to
    // do only once.
    //
    // It therefore has to REPAIR the sort key. writeCullEntry packed mesh and
    // material ids into keyBase, and changing which mesh draws invalidates both.
    // Leaving the key stale is not a cosmetic sorting problem: the submit loop
    // collapses runs of equal keys into ONE INSTANCED SUBMIT, so items at
    // different levels sharing a stale key would all be drawn with whichever
    // mesh the run started on. Hence keyBase is an out-parameter here rather
    // than something a caller might forget.
    //
    // The BOUNDS deliberately stay level 0's. A coarser mesh has slightly
    // different bounds, and letting them change with the level would make an
    // object's cull result flip as it crosses a threshold — objects popping in
    // and out at the screen edge, which is worse than a marginally conservative
    // sphere. It also keeps the LOD decision from feeding back into itself: the
    // screen height that chose the level is not altered by the choice.
    const float projYScale = proj[5];   // = 1 / tan(fovY/2); see world/lod.h
    auto applyLod = [&](const MeshRenderer& mr, const LodMesh& lod,
                        const CullSphere& sp, RenderItem& it, uint64_t& keyBase) {
        if (lod.count == 0) return;                  // inert chain
        // Level 0's cost — the counterfactual the saving is measured against.
        const uint32_t fullTris = it.mesh ? it.mesh->indexCount / 3 : 0;

        // Sentinel radii are not sizes: a missing mesh (< 0) or an unbounded one
        // (infinity) has no screen height to threshold against, so it stays at
        // full detail. Unbounded already means "missing data" to the cull, and
        // guessing a level for it would hide that.
        //
        // AND IT STILL COUNTS AS DRAWN. `trisFull` used to be banked above this
        // return while `trisDrawn` was added only at the bottom, so an item that
        // bailed out here contributed its triangles to the counterfactual and
        // ZERO to the actual — while really drawing every one of them at level 0.
        // The census reported a saving that had not happened, which is the one
        // thing a counter justifying a feature must never do. Same for the level
        // tally: bailing out is a level-0 decision and is recorded as one.
        if (!(sp.r > 0.0f) || sp.r == std::numeric_limits<float>::infinity()) {
            m_lodCount[0].fetch_add(1, std::memory_order_relaxed);
            m_lodTrisFull.fetch_add(fullTris, std::memory_order_relaxed);
            m_lodTrisDrawn.fetch_add(fullTris, std::memory_order_relaxed);
            return;
        }
        m_lodTrisFull.fetch_add(fullTris, std::memory_order_relaxed);

        // Same view-space depth as the cull computes (visibility.cpp): row-vector
        // convention, magnitude so handedness cannot collapse it to zero.
        const float zv = sp.x * view[2] + sp.y * view[6] + sp.z * view[10] + view[14];
        const float h  = rworld::lodScreenHeight(sp.r, zv < 0.0f ? -zv : zv,
                                                 projYScale);

        uint8_t level = rworld::selectLod(lod.count, lod.coarsenBelow, h);
        // Walk back toward finer levels if the chosen one does not resolve. A
        // half-cooked chain must degrade to MORE detail, never to a hole in the
        // frame — and it is counted, because silently drawing level 0 everywhere
        // is indistinguishable from LOD not working at all.
        while (level > 0) {
            const MeshHandle mh = lod.mesh[level - 1];
            if (const Mesh* lm = m_assets->getMesh(mh)) {
                it.mesh    = lm;
                it.meshKey = mh.id;
                MaterialHandle mat = mr.materialOverride.valid()
                                     ? mr.materialOverride : lm->material;
                it.material = mat;
                it.matKey   = mat.id;
                keyBase = rworld::opaqueKeyBase(it.matKey, it.meshKey);
                break;
            }
            m_lodBroken.fetch_add(1, std::memory_order_relaxed);
            if (!m_warnedLodBroken.test_and_set(std::memory_order_relaxed))
                LOG_WARN("Renderer", "LOD level %u has no mesh — falling back to a "
                                     "finer level. The scene is drawing more "
                                     "triangles than it asked to; check that every "
                                     "level in the chain is cooked.",
                         (unsigned)level);
            --level;
        }
        m_lodCount[level].fetch_add(1, std::memory_order_relaxed);
        m_lodTrisDrawn.fetch_add(it.mesh ? it.mesh->indexCount / 3 : 0,
                                 std::memory_order_relaxed);
    };

    // ── The retained scene (P3a, WO-019): capture this view's rows? ─────────
    // Only on the FIRST view of the frame for this world: §9.3's single apply
    // point, so the scene, game and backbuffer views of one frame never see
    // the table change between them. The row is captured BEFORE applyLod:
    // LOD is per view (camera-dependent), the table holds level 0 (§9.4).
    //
    // P3b (WO-072): which rows to capture comes from the world's change
    // streams (render/retained_input.h). `full` rewrites the table; otherwise
    // a row is captured only when needsRow says so. Diff mode captures every row for
    // the oracle and still WRITES only the dirty ones.
    rworld::RenderScene* scene = nullptr;
    RetainedWorld*       slot  = nullptr;
    bool                 full  = false;
    if (m_tableOn) {
        RetainedWorld& sl = m_scenes[&world];
        if (!sl.scene || !sl.scene->appliedThisFrame(m_frameNo)) {
            rworld::RetainedInput::Frame f;
            f.meshRevision     = m_assets ? m_assets->revision() : 0;
            f.skeletonRevision = m_skeletons ? m_skeletons->revision() : 0;
            f.alpha            = m_simAlpha;
            full = sl.input.read(world, f);
            // A full frame keeps the table: apply() rewrites it wholesale,
            // retiring through the fence like any other frame.
            if (!sl.scene) sl.scene = std::make_unique<rworld::RenderScene>();
            slot  = &sl;
            scene = sl.scene.get();
        }
    } else if (!m_scenes.empty()) {
        // Turned off: stop recording. The world is alive (it is being drawn),
        // so its streams are ended rather than left filling up unread.
        auto it = m_scenes.find(&world);
        if (it != m_scenes.end()) {
            it->second.input.stop(world);
            m_scenes.erase(it);
        }
    }
    const bool capture    = scene != nullptr;
    const bool captureAll = capture && (full || m_tableDiff);
    auto captureRow = [](const MeshRenderer& mr, const SkinnedMesh* skin,
                         const RenderItem& it, const CullSphere& sp, uint64_t kb) {
        rworld::RowData r;
        r.model    = it.model;
        r.sphere   = sp;
        r.keyBase  = kb;
        r.mesh     = mr.mesh;
        r.material = it.material;
        r.flags    = it.hasBounds ? rworld::kRowHasBounds : 0;
        if (it.boneMatrices && skin) {
            r.flags  |= rworld::kRowSkinned;
            r.palette = skin->paletteSlot;
        }
        return r;
    };

    RetainedList& L = m_lists[&world];
    std::vector<RenderItem>& items = L.items;
    rworld::CullStreamStore& cull  = L.cull;
    const bool interp = m_simAlpha < 1.0f;
    auto moving = [interp](const Transform& t, const PrevTransform* p) {
        return interp && p && !samePose(t, *p);
    };
    // A parented item's matrix moves with alpha when it or any ancestor does.
    auto chainMoving = [&](flecs::entity e, const Transform& tr, const PrevTransform* prev) {
        if (!interp) return false;
        if (moving(tr, prev)) return true;
        for (flecs::entity a = e.parent(); a; a = a.parent())
            if (const Transform* at = a.try_get<Transform>(); at && moving(*at, a.try_get<PrevTransform>()))
                return true;
        return false;
    };

    // Parentless: the local matrix IS the world matrix. Zero component lookups —
    // Transform, MeshRenderer and the optional PrevTransform all arrive from the
    // query, resolved once per archetype instead of once per entity.
    // ── The parentless path, as a chunk of contiguous component arrays ──────
    // Writes straight into the list at a reserved offset instead of push_back, so
    // chunks are independent and can run on different threads. Returns how many
    // it wrote, which is <= count when an item's mesh is missing. Level 0: LOD
    // is applied per view, below.
    auto extractChunk = [&](ExtractChunk& c) {
        // The one thing that would corrupt memory rather than just render wrong:
        // a chunk writing past its reserved slice. Cheap enough to keep in debug,
        // and this is the invariant every worker thread depends on being disjoint.
        assert(c.outBegin + c.count <= items.size());
        RenderItem* out = items.data() + c.outBegin;
        // The cull streams are filled HERE, in the same slice, because the model
        // matrix is already in registers — walking the items again later to build
        // them would spend the bandwidth this exists to save.
        CullSphere* sp = cull.sphere.data() + c.outBegin;
        uint64_t*   sk = cull.keyBase.data() + c.outBegin;
        uint64_t*   ow = L.owner.data() + c.outBegin;
        uint8_t*    fl = L.flag.data() + c.outBegin;

        uint32_t n = 0;
        for (uint32_t i = 0; i < c.count; ++i) {
            RenderItem& it = out[n];
            it = RenderItem{};
            if (!extractItem(c.mr[i], c.skin ? &c.skin[i] : nullptr, it)) continue;
            localMatrixLerp(c.tr[i], c.prev ? &c.prev[i] : nullptr,
                            m_simAlpha, it.model.m);
            rworld::writeCullEntry(it, sp[n], sk[n]);
            ow[n] = c.ids[i];
            fl[n] = uint8_t((moving(c.tr[i], c.prev ? &c.prev[i] : nullptr) ? kItemMoving : 0) | (c.skin ? kItemSkinned : 0));
            if (capture) {  // level 0, as the table holds (§9.4)
                rworld::CapturedRow& cr = m_capture[c.outBegin + n];
                cr.dirty = slot->input.needsRow(c.ids[i], c.tr[i], c.prev ? &c.prev[i] : nullptr);
                if (cr.dirty || captureAll) {
                    cr.owner = c.ids[i];
                    cr.row   = captureRow(c.mr[i], c.skin ? &c.skin[i] : nullptr, it, sp[n], sk[n]);
                }
            }
            ++n;
        }
        c.written = n;
    };
    std::atomic<bool> stale{false};   // a kept item's mesh no longer resolves: build again
    // Parented: walk the chain. Correctness over speed — a child's world matrix
    // genuinely depends on ancestors that this query does not hand us.
    bool childDropped = false;
    auto extractChild = [&](flecs::entity e, const Transform& tr,
                            const MeshRenderer& mr, const PrevTransform* prev,
                            const SkinnedMesh* skin, const LodMesh* lod) {
        RenderItem it;
        if (!extractItem(mr, skin, it)) { childDropped = true; return; }
        getWorldMatrixLerpFrom(e, tr, prev, m_simAlpha, it.model.m);
        // Stream entry written HERE rather than in a fix-up pass afterwards:
        // one append, everything in hand.
        CullSphere sp; uint64_t kb;
        rworld::writeCullEntry(it, sp, kb);
        // Always written: a child's matrix depends on every ancestor, which
        // its own stream entries do not cover, and children are few.
        if (capture) m_capture.push_back({e.id(), captureRow(mr, skin, it, sp, kb), true});
        const uint32_t k = (uint32_t)items.size();
        if (lod) L.childLod.push_back(k);
        L.flag.push_back(uint8_t((chainMoving(e, tr, prev) ? kItemMoving : 0) | (skin ? kItemSkinned : 0)));
        for (flecs::entity a = e.parent(); a; a = a.parent()) L.under.push_back({a.id(), k});
        L.owner.push_back(e.id());
        items.push_back(it);
        cull.sphere.push_back(sp);
        cull.keyBase.push_back(kb);
    };
    auto extractLight = [&](flecs::entity e, const Transform&, const Light& lc) {
        float m[16]; getWorldMatrixLerp(e, m_simAlpha, m);
        LightItem li;
        li.type      = lc.type;
        {
            // kelvinToRGB returns sRGB-ENCODED values (its own comment says
            // "approx sRGB [0,1]"), and this colour multiplies linear radiance in
            // the shader — so it is decoded here. Before colour stage A it went in
            // encoded: a 2700 K bulb's (G, B) of (0.654, 0.343) lit as that
            // instead of (0.385, 0.096) — blue nearly 3.6x too strong — so warm
            // lights rendered far less warm than the temperature asked for.
            bx::Vec3 kc = lc.useTemperature
                ? kelvinToRGB(lc.temperatureK) : bx::Vec3{ 1.0f, 1.0f, 1.0f };
            if (lc.useTemperature) {
                kc.x = colour::srgbToLinear(kc.x);
                kc.y = colour::srgbToLinear(kc.y);
                kc.z = colour::srgbToLinear(kc.z);
            }
            li.color = bx::Vec3{ kc.x * lc.color.x, kc.y * lc.color.y, kc.z * lc.color.z };
        }
        li.intensity = lc.intensity;
        li.range     = lc.range;
        li.position  = bx::Vec3{ m[12], m[13], m[14] };
        // A light emits along its local -Z, as a camera looks, so toward the
        // light is its local +Z in the world: row 2. It read -Z, which was
        // right only while the matrix turned the wrong way (BUG-0255).
        li.direction = bx::normalize(bx::Vec3{ m[8], m[9], m[10] });
        li.spotInnerCos = std::cos(lc.spotInner * (3.14159265f / 180.0f));
        li.spotOuterCos = std::cos(lc.spotOuter * (3.14159265f / 180.0f));
        li.castShadows  = lc.castShadows;
        m_lights.push_back(li);
    };

    // Slice every matching archetype into job-sized ranges. Serial, and cheap:
    // this walks TABLES, not entities — 20 000 objects sharing one mesh is a
    // single table, hence a few dozen chunks rather than 20 000 iterations.
    auto collectChunks = [&](ItemQuery& q) {
        m_chunks.clear();
        uint32_t total = 0;
        q.run([&](flecs::iter& it) {
            while (it.next()) {
                const uint32_t n = (uint32_t)it.count();
                if (n == 0) continue;
                const flecs::entity_t* ids = &it.entities()[0];
                auto trF = it.field<const Transform>(0);
                auto mrF = it.field<const MeshRenderer>(1);
                const Transform*    tr = &trF[0];
                const MeshRenderer* mr = &mrF[0];
                // Optional terms are absent for a whole ARCHETYPE, never per
                // entity — which is exactly why they cost nothing to read.
                const PrevTransform* prev = it.is_set(2)
                    ? &it.field<const PrevTransform>(2)[0] : nullptr;
                const SkinnedMesh* skin = it.is_set(3)
                    ? &it.field<const SkinnedMesh>(3)[0] : nullptr;
                const LodMesh* lod = it.is_set(4)
                    ? &it.field<const LodMesh>(4)[0] : nullptr;

                for (uint32_t off = 0; off < n; off += kExtractGrain) {
                    const uint32_t c = n - off < kExtractGrain ? n - off
                                                              : kExtractGrain;
                    // written/finalBegin as a kept list has them; a build
                    // sets both from what it wrote.
                    m_chunks.push_back(ExtractChunk{
                        ids + off, tr + off, mr + off,
                        prev ? prev + off : nullptr,
                        skin ? skin + off : nullptr,
                        lod ? lod + off : nullptr,
                        c, total, c, total });
                    total += c;
                }
            }
        });
        return total;
    };

    m_lights.clear();
    // Per-VIEW, not per-frame, and that is the honest reading: the census
    // describes the last view extracted. The scene and game views have different
    // cameras and legitimately pick different levels.
    for (auto& c : m_lodCount) c.store(0, std::memory_order_relaxed);
    m_lodBroken.store(0, std::memory_order_relaxed);
    m_lodTrisDrawn.store(0, std::memory_order_relaxed);
    m_lodTrisFull.store(0, std::memory_order_relaxed);

    ItemQuery* flatQ  = nullptr;
    ItemQuery* childQ = nullptr;
    if (&world == m_editorWorld) {              // editor world: cached queries
        flatQ  = &m_itemQuery;
        childQ = &m_childItemQuery;
    } else {                                    // Play snapshot: cached per world
        flatQ = &m_gameItemQuery.get(world, [](auto& b) {
            b.without(flecs::ChildOf, flecs::Wildcard); });
        childQ = &m_gameChildItemQuery.get(world, [](auto& b) {
            b.with(flecs::ChildOf, flecs::Wildcard); });
    }
    const uint32_t flatTotal = collectChunks(*flatQ);
    const bool parallel = jobs::initialized() && flatTotal >= kExtractParallelMin && m_chunks.size() > 1;
    // ONE body either way. A separate serial implementation would be the
    // version every test exercises and the parallel one the version that
    // ships — the two would drift, and the drift would be invisible.
    auto eachChunk = [&](const char* name, auto&& fn) {
        if (parallel)
            jobs::parallelFor(name, (uint32_t)m_chunks.size(), 1, [&](uint32_t begin, uint32_t end) {
                for (uint32_t k = begin; k < end; ++k) fn(m_chunks[k]);
            });
        else
            for (auto& c : m_chunks) fn(c);
    };

    // Everything from the queries: what every frame did before the list was
    // kept, and still does when it cannot be.
    auto rebuild = [&] {
        items.clear();
        cull.resize(0);   // with the items: the parented append below assumes both start empty
        for (uint64_t id : L.owner)   // the index forgets the last build's entities
            if ((uint32_t)id < L.slotOf.size()) L.slotOf[(uint32_t)id] = kNoSlot;
        for (const auto& u : L.under)
            if ((uint32_t)u.first < L.underAt.size()) L.underAt[(uint32_t)u.first] = kNoSlot;
        L.owner.clear();
        L.flag.clear();
        L.under.clear();
        L.childLod.clear();
        m_capture.clear();
        bool dropped = false;
        if (flatTotal) {   // parentless: sized up front, then filled in parallel
            items.resize(flatTotal);
            cull.resize(flatTotal);
            L.owner.resize(flatTotal);
            L.flag.resize(flatTotal);
            if (capture) m_capture.resize(flatTotal);
            eachChunk("Extract.chunk", extractChunk);
            // Compact away the gaps left by items whose mesh was missing. Skipped
            // entirely when nothing was dropped, which is every normal frame.
            m_chunks[0].finalBegin = 0;
            uint32_t write = m_chunks[0].written;
            for (std::size_t k = 1; k < m_chunks.size(); ++k) {
                ExtractChunk& c = m_chunks[k];
                c.finalBegin = write;
                if (write != c.outBegin && c.written) {
                    // Items AND streams move together, or the streams stop describing
                    // the items they are indexed alongside — which the cull would read
                    // as the wrong bounds for the wrong object, silently.
                    std::memmove(items.data() + write, items.data() + c.outBegin,
                                 c.written * sizeof(RenderItem));
                    std::memmove(cull.sphere.data() + write, cull.sphere.data() + c.outBegin,
                                 c.written * sizeof(CullSphere));
                    std::memmove(cull.keyBase.data() + write, cull.keyBase.data() + c.outBegin,
                                 c.written * sizeof(uint64_t));
                    std::memmove(L.owner.data() + write, L.owner.data() + c.outBegin,
                                 c.written * sizeof(uint64_t));
                    std::memmove(L.flag.data() + write, L.flag.data() + c.outBegin, c.written);
                    if (capture)
                        std::move(m_capture.begin() + c.outBegin,
                                  m_capture.begin() + c.outBegin + c.written,
                                  m_capture.begin() + write);
                }
                write += c.written;
            }
            dropped = write != flatTotal;
            items.resize(write);
            cull.resize(write);
            L.owner.resize(write);
            L.flag.resize(write);
            if (capture) m_capture.resize(write);
        }
        L.flatCount = (uint32_t)items.size();
        // Parented items stay serial: they need an entity handle for the
        // ancestor walk, and they are a small minority of a scene. Appended after
        // the parallel block, so nothing races with the resize above.
        childDropped = false;
        childQ->each(extractChild);
        L.sceneCount = (uint32_t)items.size();
        L.valid = !dropped && !childDropped && L.sceneCount > 0;
        if (!L.valid) return;
        // What a kept frame starts from: each entity's slot, the parented
        // items under each ancestor, and what is computed every frame.
        uint32_t maxIndex = 0;
        for (uint64_t id : L.owner) maxIndex = (uint32_t)id > maxIndex ? (uint32_t)id : maxIndex;
        if (L.slotOf.size() <= maxIndex) L.slotOf.resize(maxIndex + 1, kNoSlot);
        for (uint32_t k = 0; k < L.sceneCount; ++k) L.slotOf[(uint32_t)L.owner[k]] = k;
        std::sort(L.under.begin(), L.under.end());
        for (uint32_t u = (uint32_t)L.under.size(); u-- > 0;) {   // the first entry of each ancestor
            const uint32_t ix = (uint32_t)L.under[u].first;
            if (L.underAt.size() <= ix) L.underAt.resize(ix + 1, kNoSlot);
            L.underAt[ix] = u;
        }
        L.moving.clear();
        L.skinned.clear();
        for (uint32_t k = 0; k < L.sceneCount; ++k) {
            if (L.flag[k] & kItemMoving)  L.moving.push_back(k);
            if (L.flag[k] & kItemSkinned) L.skinned.push_back(k);
        }
        L.dirty.assign((L.sceneCount + 63) / 64, 0);
    };

    // The kept list, brought up to date: false when it cannot be (then built).
    // Visits what was reported, what is still moving and what is skinned: the
    // cost is what changed, not the world.
    auto refresh = [&]() -> bool {
        if (L.input.structural() || flatTotal != L.flatCount) return false;
        for (const ExtractChunk& c : m_chunks)   // the same entities in the same order: the chunks map to the slots
            if (std::memcmp(c.ids, L.owner.data() + c.outBegin, c.count * sizeof(uint64_t)) != 0)
                return false;
        uint64_t* bits = L.dirty.data();
        auto mark = [bits](uint32_t k) { bits[k >> 6] |= 1ull << (k & 63); };
        for (uint64_t id : L.input.changed()) {
            const uint32_t ix = (uint32_t)id;
            if (ix < L.slotOf.size()) {
                const uint32_t k = L.slotOf[ix];
                if (k < L.sceneCount && L.owner[k] == id) mark(k);
            }
            if (ix < L.underAt.size() && L.underAt[ix] != kNoSlot)   // the parented items under it
                for (uint32_t u = L.underAt[ix]; u < L.under.size() && L.under[u].first == id; ++u)
                    mark(L.under[u].second);
        }
        for (uint32_t k : L.moving)  mark(k);
        for (uint32_t k : L.skinned) mark(k);
        m_dirty.clear();   // in slot order, each once; the bits cleared for the next pass
        for (std::size_t wd = 0; wd < L.dirty.size(); ++wd) {
            for (uint64_t b = bits[wd]; b; b &= b - 1)
                m_dirty.push_back(uint32_t(wd * 64 + (uint32_t)std::countr_zero(b)));
            bits[wd] = 0;
        }

        // Parentless first, from the chunks (component data only: any thread).
        const uint32_t flatDirty = uint32_t(std::lower_bound(m_dirty.begin(), m_dirty.end(), L.flatCount) - m_dirty.begin());
        auto flatOne = [&](uint32_t k) {
            const auto ci = std::upper_bound(m_chunks.begin(), m_chunks.end(), k,
                [](uint32_t v, const ExtractChunk& c) { return v < c.outBegin; }) - 1;
            const ExtractChunk& c = *ci;
            const uint32_t i = k - c.outBegin;
            const PrevTransform* prev = c.prev ? &c.prev[i] : nullptr;
            RenderItem& it = items[k];
            it = RenderItem{};
            if (!extractItem(c.mr[i], c.skin ? &c.skin[i] : nullptr, it)) {
                stale.store(true, std::memory_order_relaxed);
                return;
            }
            localMatrixLerp(c.tr[i], prev, m_simAlpha, it.model.m);
            rworld::writeCullEntry(it, cull.sphere[k], cull.keyBase[k]);
            L.flag[k] = uint8_t((moving(c.tr[i], prev) ? kItemMoving : 0) | (c.skin ? kItemSkinned : 0));
        };
        if (jobs::initialized() && flatDirty >= kExtractParallelMin)
            jobs::parallelFor("Extract.refresh", flatDirty, kExtractGrain, [&](uint32_t begin, uint32_t end) {
                for (uint32_t d = begin; d < end; ++d) flatOne(m_dirty[d]);
            });
        else
            for (uint32_t d = 0; d < flatDirty; ++d) flatOne(m_dirty[d]);
        if (stale.load(std::memory_order_relaxed)) return false;

        // Parented: an entity handle each, for the ancestor walk, so serial.
        for (std::size_t d = flatDirty; d < m_dirty.size(); ++d) {
            const uint32_t k = m_dirty[d];
            const flecs::entity e(world, L.owner[k]);
            const Transform* tr = e.try_get<Transform>();
            const MeshRenderer* mr = e.try_get<MeshRenderer>();
            if (!tr || !mr) return false;
            const PrevTransform* prev = e.try_get<PrevTransform>();
            const SkinnedMesh* skin = e.try_get<SkinnedMesh>();
            RenderItem& it = items[k];
            it = RenderItem{};
            if (!extractItem(*mr, skin, it)) return false;
            getWorldMatrixLerpFrom(e, *tr, prev, m_simAlpha, it.model.m);
            rworld::writeCullEntry(it, cull.sphere[k], cull.keyBase[k]);
            L.flag[k] = uint8_t((chainMoving(e, *tr, prev) ? kItemMoving : 0) | (skin ? kItemSkinned : 0));
        }
        L.moving.clear();   // every moving one was marked, so this is all of them
        for (uint32_t k : m_dirty)
            if (L.flag[k] & kItemMoving) L.moving.push_back(k);
        return true;
    };

    const bool retain = m_listOn && !m_tableOn;   // the table's diff mode needs every row captured
    bool upToDate = false;
    if (!retain) {
        if (L.input.started()) L.input.stop(world);   // the world is alive: it is being drawn
        L.valid = false;
    } else if (L.valid && L.frame == m_frameNo) {
        upToDate = flatTotal == L.flatCount;   // a later view of this frame
    } else if (L.valid) {
        rworld::RetainedInput::Frame f;
        f.meshRevision     = m_assets ? m_assets->revision() : 0;
        f.skeletonRevision = m_skeletons ? m_skeletons->revision() : 0;
        f.alpha            = m_simAlpha;
        upToDate = !L.input.read(world, f) && refresh();
        if (upToDate) { L.kept = true; L.computed = (uint32_t)m_dirty.size(); }
    }
    if (!upToDate) {
        rebuild();
        L.kept = false;
        L.computed = L.sceneCount;
        if (retain && L.valid) {
            // From here on, what changed: read now so the next frame sees only
            // what follows. Begun only once the world holds an item, so an empty
            // world never makes a change stream (empty_game_budget_test).
            rworld::RetainedInput::Frame f;
            f.meshRevision     = m_assets ? m_assets->revision() : 0;
            f.skeletonRevision = m_skeletons ? m_skeletons->revision() : 0;
            f.alpha            = m_simAlpha;
            L.input.read(world, f);
        }
    }
    L.frame = m_frameNo;
    // The last view's submitted draws go; this view appends its own below.
    items.resize(L.sceneCount);
    cull.resize(L.sceneCount);
    assert(cull.size() == items.size());

    // The single apply point of this frame for this world (§9.3), and, in
    // diff mode, the check that the retained table agrees with a rebuild.
    if (capture) {
        assert(m_capture.size() == items.size());
        ENGINE_PROFILE_SCOPE("Render.table");
        if (full) scene->apply(m_capture, m_frameNo);
        else      scene->applyChanged(m_capture, slot->input.touched(), m_frameNo);
        slot->full = full;
        slot->rowsWritten = 0;
        for (const rworld::CapturedRow& c : m_capture) slot->rowsWritten += c.dirty ? 1 : 0;
        slot->windowWritten += slot->rowsWritten;
        slot->windowRows    += scene->liveCount();
        slot->windowFull    += full ? 1 : 0;
        if (++slot->windowFrames == 300) {
            LOG_INFO("Renderer", "retained table: %.1f of %.1f rows written per frame over %llu frames "
                     "(%llu full rewrites)%s",
                     slot->windowWritten / 300.0, slot->windowRows / 300.0,
                     (unsigned long long)slot->windowFrames, (unsigned long long)slot->windowFull,
                     m_tableDiff ? ", each checked against a rebuild" : "");
            slot->windowWritten = slot->windowRows = slot->windowFrames = slot->windowFull = 0;
        }
        if (m_tableDiff) {
            const std::string d = scene->diff(m_capture);
            if (!d.empty()) {
                LOG_ERROR("Renderer", "retained table diverged from a rebuild at frame %llu: %s",
                          (unsigned long long)m_frameNo, d.c_str());
                std::abort();   // a debug mode: the first divergence is the finding
            }
        }
    }

    // ── LOD, per view: level 0 again, then this camera's level ──────────────
    // Only the items with a chain. An item is put back to level 0 (mesh,
    // material, keys, sphere) before the level is chosen, because the list
    // keeps whatever the last view chose.
    auto lodChunk = [&](ExtractChunk& c) {
        if (!c.lod) return;
        const bool dense = c.written == c.count;
        uint32_t k = c.finalBegin;
        for (uint32_t i = 0; i < c.count; ++i) {
            if (!dense && !m_assets->getMesh(c.mr[i].mesh)) continue;   // dropped by the build
            RenderItem& it = items[k];
            extractItem(c.mr[i], c.skin ? &c.skin[i] : nullptr, it);
            rworld::writeCullEntry(it, cull.sphere[k], cull.keyBase[k]);
            applyLod(c.mr[i], c.lod[i], cull.sphere[k], it, cull.keyBase[k]);
            ++k;
        }
    };
    eachChunk("Extract.lod", lodChunk);
    for (uint32_t k : L.childLod) {
        const flecs::entity e(world, L.owner[k]);
        const MeshRenderer* mr = e.try_get<MeshRenderer>();
        const LodMesh* lod = e.try_get<LodMesh>();
        if (!mr || !lod) continue;
        RenderItem& it = items[k];
        extractItem(*mr, e.try_get<SkinnedMesh>(), it);
        rworld::writeCullEntry(it, cull.sphere[k], cull.keyBase[k]);
        applyLod(*mr, *lod, cull.sphere[k], it, cull.keyBase[k]);
    }

    if (&world == m_editorWorld) m_lightQuery.each(extractLight);
    else                        m_gameLightQuery.get(world).each(extractLight);

    // ── Externally submitted geometry (submit) ───────────────────────────────
    // Appended per VIEW, not per frame: the same submission belongs in the
    // scene view and the game view alike, exactly as an entity's mesh does.
    // frame() clears the list, so a system re-submits each frame.
    // Under the lock: a kit may still be submitting from a job thread while the
    // main thread extracts. Copied out rather than held for the whole loop —
    // getMesh() and writeCullEntry() have no business running inside a lock a
    // worker thread is waiting on.
    std::vector<ExternalDraw> external;
    {
        std::lock_guard<std::mutex> lk(m_externalMtx);
        external = m_externalDraws;
    }
    for (const auto& ed : external) {
        const Mesh* mesh = m_assets ? m_assets->getMesh(ed.mesh) : nullptr;
        if (!mesh) continue;              // stale handle: drop, never draw junk
        RenderItem it;
        it.model    = ed.model;
        it.mesh     = mesh;
        it.material = ed.material.valid() ? ed.material : mesh->material;
        it.meshKey  = ed.mesh.id;
        it.matKey   = it.material.id;
        // Bounds come from the MESH, so submitted geometry is frustum-culled
        // like everything else. A system that wanted to bypass culling would
        // have to lie about its bounds, and that is the right amount of hard.
        //
        // `mesh->hasBounds()`, NOT `true`: a mesh whose boundsMin/Max are still
        // +/-infinity has a centre of (inf + -inf)/2 = NaN, and forcing the flag
        // made writeCullEntry build a NaN sphere — which never equals the
        // infinity sentinel, so it took the normal path with a NaN depth and a
        // garbage sort key. The entity path has always read the mesh; this one
        // now agrees with it, and an unbounded mesh gets the documented
        // "never culled" sentinel instead.
        it.hasBounds = mesh->hasBounds();
        if (it.hasBounds) {
            it.boundsCenter = mesh->boundsCenter();
            it.boundsSize   = mesh->boundsSize();
        }
        // Same one-call append as the entity paths, so the item and its cull
        // stream entry cannot drift apart.
        CullSphere sp; uint64_t kb;
        rworld::writeCullEntry(it, sp, kb);
        items.push_back(it);
        cull.sphere.push_back(sp);
        cull.keyBase.push_back(kb);
    }

    rv.items   = { items.data(),  items.size() };
    rv.cull    = cull.view();
    rv.lights  = { m_lights.data(), m_lights.size() };
    rv.ambient = 0.25f;
    return rv;
}

LodCensus SceneExtractor::lodCensus() const {
    LodCensus c;
    for (std::size_t i = 0; i < rworld::kMaxLodLevels; ++i)
        c.level[i] = m_lodCount[i].load(std::memory_order_relaxed);
    c.broken    = m_lodBroken.load(std::memory_order_relaxed);
    c.trisDrawn = m_lodTrisDrawn.load(std::memory_order_relaxed);
    c.trisFull  = m_lodTrisFull.load(std::memory_order_relaxed);
    return c;
}

void SceneExtractor::attach(flecs::world& editorWorld, AssetRegistry& assets,
                            SkeletonRegistry* skeletons) {
    m_editorWorld = &editorWorld;
    m_assets      = &assets;
    m_skeletons   = skeletons;
    // The retained scene (P3a, WO-019): opt-in until something reads it.
    if (const char* e = std::getenv("ENGINE_RENDER_TABLE_DIFF"); e && *e && *e != '0')
        setRetainedTable(true, true);
    else if (const char* t = std::getenv("ENGINE_RENDER_TABLE"); t && *t && *t != '0')
        setRetainedTable(true);
    if (const char* l = std::getenv("ENGINE_RENDER_LIST"); l && *l == '0') setRetainedList(false);
    // Partitioned on ChildOf — see the declarations in scene_extractor.h for why.
    m_itemQuery = editorWorld.query_builder<const Transform, const MeshRenderer,
                                            const PrevTransform*,
                                            const SkinnedMesh*,
                                            const LodMesh*>()
                      .without(flecs::ChildOf, flecs::Wildcard).cached().build();
    m_childItemQuery = editorWorld.query_builder<const Transform, const MeshRenderer,
                                                 const PrevTransform*,
                                                 const SkinnedMesh*,
                                                 const LodMesh*>()
                      .with(flecs::ChildOf, flecs::Wildcard).cached().build();
    // Cached, as WorldQueryCache's are (world_query_cache.h): used every frame.
    m_lightQuery = editorWorld.query_builder<const Transform, const Light>().cached().build();
}

// EVERY per-world query cache must be listed here. A missed one does not leak,
// it dangles: a new world can land at the same address and false-match the old
// query. Adding a cache here means adding a line here.
void SceneExtractor::resetWorldCaches() {
    m_gameItemQuery.reset();
    m_gameChildItemQuery.reset();
    m_gameLightQuery.reset();
    // The play world's retained scene dies with it; the editor world's stays.
    for (auto it = m_scenes.begin(); it != m_scenes.end();)
        it = (it->first == m_editorWorld) ? std::next(it) : m_scenes.erase(it);
    for (auto it = m_lists.begin(); it != m_lists.end();)   // and its render list
        it = (it->first == m_editorWorld) ? std::next(it) : m_lists.erase(it);
}

void SceneExtractor::submit(MeshHandle mesh, MaterialHandle material,
                            const float model[16]) {
    if (!mesh.valid() || !model) return;
    // LOCKED, because the caller may be a job. The same commit that added this
    // also handed kits `engineJobsParallelFor`, and the documented use case is a
    // kit's particle system — so submitting from worker threads is the expected
    // pattern, not an abuse. An unlocked push_back there is a torn size plus a
    // reallocation racing every other worker's write. The cost is one
    // uncontended lock per SUBMITTED MESH, which is nothing beside the draw it
    // becomes; this is not the per-item hot path that made SkinPalettePool go
    // lock-free.
    std::lock_guard<std::mutex> lk(m_externalMtx);
    // A hard cap, because this list is filled by code the engine does not own.
    // A kit with a runaway loop would otherwise grow it without bound inside a
    // single frame. Latched, like every other renderer diagnostic.
    if (m_externalDraws.size() >= kMaxExternalDraws) {
        ++m_externalDropped;
        if (!m_warnedExternalCeiling) {
            m_warnedExternalCeiling = true;
            LOG_ERROR("Renderer", "submitDraw ceiling reached (%u) — further "
                      "submissions this frame are DROPPED and the frame is "
                      "incomplete. A caller is submitting without bound.",
                      (unsigned)kMaxExternalDraws);
        }
        return;
    }
    ExternalDraw ed;
    ed.mesh     = mesh;
    ed.material = material;
    std::memcpy(&ed.model, model, sizeof(float) * 16);
    m_externalDraws.push_back(ed);
}

// Per-frame reset that needs NO DEVICE, so the headless runtime can call it too.
//
// It used to live in frame(), beside bgfx::frame() — and the runtime calls that
// only when it has a window (`if (!m_headless)`), while binding the draw-submit
// API unconditionally. So on a dedicated server every submission accumulated for
// the life of the process: nothing cleared the list and nothing ever drew it.
// ~480 KB/s at 100 submissions a tick. The comment claiming "headless is a no-op"
// was reasoning about the API binding, not about this list.
void SceneExtractor::endFrame() {
    std::lock_guard<std::mutex> lk(m_externalMtx);
    // Cleared at the END of the frame, not before extraction: every view built
    // this frame must see the same submissions, and the caller submits before
    // the frame is drawn. Clearing at extraction would give the game view an
    // empty list whenever the scene view extracted first.
    m_externalDraws.clear();
    m_externalDropped = 0;
    m_warnedExternalCeiling = false;   // one report per frame, not per process
    ++m_frameNo;   // the retained scene's fence clock (render_scene.h)
}

uint32_t SceneExtractor::submittedCount() const {
    std::lock_guard<std::mutex> lk(m_externalMtx);
    return (uint32_t)m_externalDraws.size();
}

uint32_t SceneExtractor::droppedCount() const {
    std::lock_guard<std::mutex> lk(m_externalMtx);
    return m_externalDropped;
}
