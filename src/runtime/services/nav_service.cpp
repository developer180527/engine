// ── NavService implementation ────────────────────────────────────────────────
// A textbook Recast "solo mesh" bake (heightfield → compact → regions →
// contours → poly mesh → detail → Detour navmesh) plus a Detour query object.
// The intermediate Recast structures are scratch — only the Detour navmesh +
// query survive the build. See recastnavigation's Sample_SoloMesh for the
// canonical version of this pipeline.
#include "runtime/services/nav_service.h"

#include <cmath>
#include <cstring>

#include <Recast.h>
#include <RecastAlloc.h>
#include <DetourAlloc.h>
#include <DetourNavMesh.h>
#include <DetourNavMeshBuilder.h>
#include <DetourNavMeshQuery.h>
#include <DetourCommon.h>

#include "core/logger.h"
#include "core/memory/mem.h"

namespace nav {

namespace {
constexpr int   kMaxPolyPath   = 256;   // Detour corridor cap per query
constexpr float kSearchExt[3]  = {2.0f, 4.0f, 2.0f};  // findNearestPoly box
constexpr unsigned short kFlagWalk = 0x01;

// ── Recast/Detour onto the engine allocator ─────────────────────────────────
// Both libraries default to plain malloc — `DetourAlloc.cpp` is literally
// `return malloc(size)` — and neither was hooked, so every navmesh and every
// query object allocated OUTSIDE the engine: off the tagged TLSF heaps, absent
// from the VRAM/heap census, and invisible to the budget the census exists to
// enforce.
//
// This is not bake-time-only, which is what made it worth fixing. `dtAllocNavMesh`
// and `dtAllocNavMeshQuery` run at load, `dtNavMeshQuery::init` allocates its node
// pools there too, and the whole path is exposed to Kits through the FROZEN API
// table as `EngineApiNavV1` — so a Kit doing pathfinding was allocating engine
// data through libc while every other subsystem went through mem::.
//
// The hooks are process-global and set here rather than in runtime_boot, because
// nothing can allocate through Recast or Detour without going through this
// translation unit first, and a hook installed next to its only user cannot be
// left behind when the user moves.
//
// The alignment is `alignof(max_align_t)`: neither library takes an alignment
// parameter, so it is asking for malloc's guarantee and must get at least that.
// See BUG-0028 — under-promising here is exactly the defect that produced a
// crash on x64 and nothing on arm64.
//
// Recast only builds, so everything it allocates is scratch, and so is Detour's
// TEMP: they go to NavBake, which is empty when a bake ends. On Nav, the navmesh
// and query would sit in the same 2 MB blocks as the scratch and keep 3 MB of
// freed heightfields resident for the whole game; apart, mem::trim() gives the
// bake's blocks back.
void* navAlloc(size_t size, rcAllocHint)  { return mem::alloc(size, alignof(max_align_t), mem::Tag::NavBake); }
void* navAllocDt(size_t size, dtAllocHint hint) {
    return mem::alloc(size, alignof(max_align_t), hint == DT_ALLOC_TEMP ? mem::Tag::NavBake : mem::Tag::Nav);
}
void  navFree(void* p)                    { mem::free(p); }

// Installed once, before any Recast or Detour call. A function-local static's
// initialiser is thread-safe and runs exactly once, which is what this needs:
// NavService can be constructed from more than one place and the hooks must not
// be reinstalled after allocations already exist — a later swap would hand
// pointers from the old allocator to the new one's free().
void installNavAllocators() {
    static const bool once = [] {
        rcAllocSetCustom(navAlloc,   navFree);
        dtAllocSetCustom(navAllocDt, navFree);
        return true;
    }();
    (void)once;
}
} // namespace

struct NavService::Impl {
    dtNavMesh*      mesh  = nullptr;
    dtNavMeshQuery* query = nullptr;
    dtQueryFilter   filter;
    // A loaded mesh's bytes, which Detour links in place and does not own
    // (a baked one's are Detour's: DT_TILE_FREE_DATA). Freed after the mesh,
    // through Detour's allocator, which is the engine's (mem::Tag::Nav).
    unsigned char* loaded = nullptr;

    ~Impl() { reset(); }
    void reset() {
        if (query) { dtFreeNavMeshQuery(query); query = nullptr; }
        if (mesh)  { dtFreeNavMesh(mesh);       mesh  = nullptr; }
        if (loaded) { dtFree(loaded); loaded = nullptr; }
    }
};

NavService::NavService() : m_impl(new Impl) {
    // BEFORE anything else: `Impl` holds no Recast/Detour allocations yet, but
    // the very next call that does must already see the engine allocator. A hook
    // installed after the first allocation would leave pointers from libc's heap
    // to be freed through mem::, which the registry forwards to std::free — safe,
    // but it would make the census silently under-count forever.
    installNavAllocators();
    m_impl->filter.setIncludeFlags(kFlagWalk);
    m_impl->filter.setExcludeFlags(0);
}
NavService::~NavService() { delete m_impl; }

bool NavService::ready() const { return m_impl->mesh && m_impl->query; }
void NavService::clear()       { m_impl->reset(); }

bool NavService::build(const float* verts, int vertCount,
                       const int* tris, int triCount, const BuildConfig& c) {
    m_impl->reset();
    if (!verts || !tris || vertCount < 3 || triCount < 1) {
        LOG_WARN("Nav", "build skipped — empty/degenerate geometry (%d verts, %d tris)",
                 vertCount, triCount);
        return false;
    }

    rcContext ctx(false);   // no timers

    rcConfig cfg{};
    cfg.cs                     = c.cellSize;
    cfg.ch                     = c.cellHeight;
    cfg.walkableSlopeAngle     = c.agentMaxSlope;
    cfg.walkableHeight         = (int)std::ceil (c.agentHeight   / cfg.ch);
    cfg.walkableClimb          = (int)std::floor(c.agentMaxClimb / cfg.ch);
    cfg.walkableRadius         = (int)std::ceil (c.agentRadius   / cfg.cs);
    cfg.maxEdgeLen             = (int)(c.edgeMaxLen / c.cellSize);
    cfg.maxSimplificationError = c.edgeMaxError;
    cfg.minRegionArea          = (int)rcSqr(c.regionMinSize);
    cfg.mergeRegionArea        = (int)rcSqr(c.regionMergeSz);
    cfg.maxVertsPerPoly        = c.maxVertsPerPoly;
    cfg.detailSampleDist       = c.detailSampleDist < 0.9f ? 0 : c.cellSize * c.detailSampleDist;
    cfg.detailSampleMaxError   = c.cellHeight * c.detailSampleMaxErr;

    rcCalcBounds(verts, vertCount, cfg.bmin, cfg.bmax);
    rcCalcGridSize(cfg.bmin, cfg.bmax, cfg.cs, &cfg.width, &cfg.height);

    // Reject degenerate input (NaN/Inf coords, or absurd extents) BEFORE Recast
    // rasterizes a giant heightfield and hangs/OOMs the process. NaN bounds make
    // rcCalcGridSize produce garbage grid dims — cap the cell count too.
    if (!std::isfinite(cfg.bmin[0]) || !std::isfinite(cfg.bmin[1]) || !std::isfinite(cfg.bmin[2]) ||
        !std::isfinite(cfg.bmax[0]) || !std::isfinite(cfg.bmax[1]) || !std::isfinite(cfg.bmax[2]) ||
        cfg.width <= 0 || cfg.height <= 0 ||
        (int64_t)cfg.width * (int64_t)cfg.height > 64'000'000) {
        LOG_WARN("Nav", "build rejected — degenerate bounds / %dx%d grid too large",
                 cfg.width, cfg.height);
        return false;
    }

    // Scratch structures — freed at the end regardless of success.
    rcHeightfield*        solid = rcAllocHeightfield();
    rcCompactHeightfield* chf   = rcAllocCompactHeightfield();
    rcContourSet*         cset  = rcAllocContourSet();
    rcPolyMesh*           pmesh = rcAllocPolyMesh();
    rcPolyMeshDetail*     dmesh = rcAllocPolyMeshDetail();
    unsigned char*        areas = new unsigned char[triCount];
    unsigned char*        navData = nullptr;
    bool ok = false;
    int polys = 0;   // for the log, after the poly mesh is freed

    auto fail = [&](const char* why) {
        LOG_ERROR("Nav", "build failed: %s", why);
        return false;
    };

    do {
        if (!solid || !chf || !cset || !pmesh || !dmesh || !areas) { fail("alloc"); break; }
        if (!rcCreateHeightfield(&ctx, *solid, cfg.width, cfg.height,
                                 cfg.bmin, cfg.bmax, cfg.cs, cfg.ch)) { fail("heightfield"); break; }

        std::memset(areas, 0, (size_t)triCount);
        rcMarkWalkableTriangles(&ctx, cfg.walkableSlopeAngle, verts, vertCount,
                                tris, triCount, areas);
        if (!rcRasterizeTriangles(&ctx, verts, vertCount, tris, areas, triCount,
                                  *solid, cfg.walkableClimb)) { fail("rasterize"); break; }

        rcFilterLowHangingWalkableObstacles(&ctx, cfg.walkableClimb, *solid);
        rcFilterLedgeSpans(&ctx, cfg.walkableHeight, cfg.walkableClimb, *solid);
        rcFilterWalkableLowHeightSpans(&ctx, cfg.walkableHeight, *solid);

        if (!rcBuildCompactHeightfield(&ctx, cfg.walkableHeight, cfg.walkableClimb,
                                       *solid, *chf)) { fail("compact"); break; }
        if (!rcErodeWalkableArea(&ctx, cfg.walkableRadius, *chf)) { fail("erode"); break; }
        if (!rcBuildDistanceField(&ctx, *chf)) { fail("distfield"); break; }
        if (!rcBuildRegions(&ctx, *chf, 0, cfg.minRegionArea,
                            cfg.mergeRegionArea)) { fail("regions"); break; }
        if (!rcBuildContours(&ctx, *chf, cfg.maxSimplificationError,
                             cfg.maxEdgeLen, *cset)) { fail("contours"); break; }
        if (cset->nconts == 0) { fail("no contours (geometry not walkable?)"); break; }
        if (!rcBuildPolyMesh(&ctx, *cset, cfg.maxVertsPerPoly, *pmesh)) { fail("polymesh"); break; }
        if (!rcBuildPolyMeshDetail(&ctx, *pmesh, *chf, cfg.detailSampleDist,
                                   cfg.detailSampleMaxError, *dmesh)) { fail("detail"); break; }

        polys = pmesh->npolys;
        // Tag every walkable poly with our single walk flag for the filter.
        for (int i = 0; i < pmesh->npolys; ++i)
            if (pmesh->areas[i] == RC_WALKABLE_AREA) pmesh->flags[i] = kFlagWalk;

        dtNavMeshCreateParams p{};
        p.verts = pmesh->verts; p.vertCount = pmesh->nverts;
        p.polys = pmesh->polys; p.polyAreas = pmesh->areas; p.polyFlags = pmesh->flags;
        p.polyCount = pmesh->npolys; p.nvp = pmesh->nvp;
        p.detailMeshes = dmesh->meshes; p.detailVerts = dmesh->verts;
        p.detailVertsCount = dmesh->nverts; p.detailTris = dmesh->tris;
        p.detailTriCount = dmesh->ntris;
        p.walkableHeight = c.agentHeight; p.walkableRadius = c.agentRadius;
        p.walkableClimb = c.agentMaxClimb;
        rcVcopy(p.bmin, pmesh->bmin); rcVcopy(p.bmax, pmesh->bmax);
        p.cs = cfg.cs; p.ch = cfg.ch; p.buildBvTree = true;

        int navDataSize = 0;
        if (!dtCreateNavMeshData(&p, &navData, &navDataSize)) { fail("dtCreateNavMeshData"); break; }

        m_impl->mesh = dtAllocNavMesh();
        if (!m_impl->mesh) { fail("alloc navmesh"); break; }
        if (dtStatusFailed(m_impl->mesh->init(navData, navDataSize, DT_TILE_FREE_DATA))) {
            fail("navmesh init"); break;
        }
        navData = nullptr;   // owned by the navmesh now (DT_TILE_FREE_DATA)

        m_impl->query = dtAllocNavMeshQuery();
        if (!m_impl->query || dtStatusFailed(m_impl->query->init(m_impl->mesh, 2048))) {
            fail("query init"); break;
        }
        ok = true;
    } while (false);

    rcFreeHeightField(solid);
    rcFreeCompactHeightfield(chf);
    rcFreeContourSet(cset);
    rcFreePolyMesh(pmesh);
    rcFreePolyMeshDetail(dmesh);
    delete[] areas;
    if (navData) dtFree(navData);
    if (!ok) m_impl->reset();
    else LOG_SUCCESS("Nav", "navmesh baked — %d polys from %d tris", polys, triCount);
    return ok;
}

// ── A saved mesh, checked (WO-125) ───────────────────────────────────────────
// Detour's addTile reads the header's counts and points into the bytes after
// it with no size check, and its queries follow polygon, detail and tree
// indices without bounds: a mesh read from a scene file is checked here, every
// field Detour reads, before it is handed over. Only what the bake makes is
// accepted: one tile, no off-mesh links.
namespace {
size_t align4(size_t n) { return (n + 3) & ~size_t(3); }
bool finite3(const float* v) { return std::isfinite(v[0]) && std::isfinite(v[1]) && std::isfinite(v[2]); }
}  // namespace

bool NavService::valid(const uint8_t* data, size_t size, std::string* why) {
    auto no = [&](const char* w) { if (why) *why = w; return false; };
    const size_t headerSize = align4(sizeof(dtMeshHeader));
    if (!data || size < headerSize) return no("shorter than its header");
    dtMeshHeader h;
    std::memcpy(&h, data, sizeof h);
    static_assert(DT_VERTS_PER_POLYGON == 6, "the corner check below assumes Detour's six");
    if (h.magic != DT_NAVMESH_MAGIC) return no("not a navigation mesh (magic)");
    if (h.version != DT_NAVMESH_VERSION) return no("a navigation mesh of another version: bake it again");
    constexpr int kMax = 1 << 24;
    const int counts[] = {h.polyCount, h.vertCount, h.maxLinkCount, h.detailMeshCount, h.detailVertCount,
                          h.detailTriCount, h.bvNodeCount, h.offMeshConCount};
    for (int c : counts) if (c < 0 || c > kMax) return no("a count out of range");
    if (h.polyCount == 0 || h.vertCount < 3) return no("no polygons");
    if (h.offMeshConCount != 0 || h.offMeshBase != h.polyCount) return no("off-mesh links, which a bake never makes");
    if (h.detailMeshCount != h.polyCount) return no("detail meshes and polygons differ in number");
    if (h.x != 0 || h.y != 0 || h.layer != 0) return no("not the one tile a bake makes");
    if (!finite3(h.bmin) || !finite3(h.bmax) || !std::isfinite(h.walkableHeight) || !std::isfinite(h.walkableRadius) ||
        !std::isfinite(h.walkableClimb) || !(h.bvQuantFactor > 0.0f) || !std::isfinite(h.bvQuantFactor))
        return no("bounds or agent not finite");
    // A query quantizes a box inside the bounds to 16 bits (queryPolygonsInTile):
    // the bounds must be the right way round and fit, as a bake's do.
    for (int a = 0; a < 3; ++a)
        if (!(h.bmin[a] <= h.bmax[a]) || !((h.bmax[a] - h.bmin[a]) * h.bvQuantFactor < 65534.0f))
            return no("bounds too large for the tile's grid");
    // Detour's tile size is the bounds' width and depth, a divisor (calcTileLoc).
    if (!(h.bmax[0] - h.bmin[0] >= 0.01f) || !(h.bmax[2] - h.bmin[2] >= 0.01f)) return no("a tile under a centimetre across");
    const size_t vertsSize = align4(sizeof(float) * 3 * (size_t)h.vertCount);
    const size_t polysSize = align4(sizeof(dtPoly) * (size_t)h.polyCount);
    const size_t linksSize = align4(sizeof(dtLink) * (size_t)h.maxLinkCount);
    const size_t detailMeshesSize = align4(sizeof(dtPolyDetail) * (size_t)h.detailMeshCount);
    const size_t detailVertsSize = align4(sizeof(float) * 3 * (size_t)h.detailVertCount);
    const size_t detailTrisSize = align4(4 * (size_t)h.detailTriCount);
    const size_t bvtreeSize = align4(sizeof(dtBVNode) * (size_t)h.bvNodeCount);
    const size_t total = headerSize + vertsSize + polysSize + linksSize + detailMeshesSize + detailVertsSize +
                         detailTrisSize + bvtreeSize;
    if (total != size) return no("its size is not what its counts say");

    // Read in place, copied out field by field: the bytes need not be aligned.
    const uint8_t* at = data + headerSize;
    const uint8_t* verts = at;           at += vertsSize;
    const uint8_t* polys = at;           at += polysSize + linksSize;
    const uint8_t* details = at;         at += detailMeshesSize;
    const uint8_t* detailVerts = at;     at += detailVertsSize;
    const uint8_t* detailTris = at;      at += detailTrisSize;
    const uint8_t* bv = at;
    for (int i = 0; i < h.vertCount; ++i) {
        float v[3]; std::memcpy(v, verts + 12 * (size_t)i, 12);
        if (!finite3(v)) return no("a vertex not finite");
    }
    for (int i = 0; i < h.detailVertCount; ++i) {
        float v[3]; std::memcpy(v, detailVerts + 12 * (size_t)i, 12);
        if (!finite3(v)) return no("a detail vertex not finite");
    }
    for (int i = 0; i < h.polyCount; ++i) {
        dtPoly p;
        std::memcpy(&p, polys + sizeof(dtPoly) * (size_t)i, sizeof p);
        if (p.vertCount < 3 || p.vertCount > DT_VERTS_PER_POLYGON) return no("a polygon with a bad corner count");
        if (p.getType() != DT_POLYTYPE_GROUND) return no("a polygon that is not ground");
        for (int j = 0; j < p.vertCount; ++j) {
            if (p.verts[j] >= h.vertCount) return no("a polygon corner out of range");
            const unsigned short n = p.neis[j];
            if (n & DT_EXT_LINK) { if ((n & ~DT_EXT_LINK) > 7) return no("an outer edge out of range"); }
            else if (n > h.polyCount) return no("a neighbour out of range");
        }
        dtPolyDetail d;
        std::memcpy(&d, details + sizeof(dtPolyDetail) * (size_t)i, sizeof d);
        if ((size_t)d.vertBase + d.vertCount > (size_t)h.detailVertCount ||
            (size_t)d.triBase + d.triCount > (size_t)h.detailTriCount)
            return no("a detail mesh out of range");
        // Detour finds the nearest point on a polygon from its detail edges,
        // and reads through a null pointer when it finds none: each polygon
        // needs a triangle, each triangle three corners, and some edge on the
        // polygon's boundary, as every bake gives it.
        if (d.triCount == 0) return no("a polygon with no detail triangles");
        bool boundary = false;
        for (unsigned k = 0; k < d.triCount; ++k) {
            const uint8_t* t = detailTris + 4 * ((size_t)d.triBase + k);
            for (int c = 0; c < 3; ++c)
                if (t[c] >= p.vertCount + d.vertCount) return no("a detail triangle out of range");
            if (t[0] == t[1] || t[1] == t[2] || t[0] == t[2]) return no("a detail triangle with a repeated corner");
            for (int edge = 0; edge < 3; ++edge)
                boundary |= (dtGetDetailTriEdgeFlags(t[3], edge) & DT_DETAIL_EDGE_BOUNDARY) != 0;
        }
        if (!boundary) return no("a polygon with no boundary edge");
    }
    // The tree: a leaf names a polygon; an inner node skips forward past its
    // children, never past the end.
    for (int i = 0; i < h.bvNodeCount; ++i) {
        dtBVNode n;
        std::memcpy(&n, bv + sizeof(dtBVNode) * (size_t)i, sizeof n);
        if (n.i >= 0 ? n.i >= h.polyCount : (int64_t)i - (int64_t)n.i > (int64_t)h.bvNodeCount)
            return no("a tree node out of range");
    }
    return true;
}

bool NavService::load(const uint8_t* data, size_t size, std::string* why) {
    m_impl->reset();
    if (!valid(data, size, why)) return false;
    // max_align_t's alignment (navAllocDt), which Detour's structs need.
    m_impl->loaded = static_cast<unsigned char*>(dtAlloc(size, DT_ALLOC_PERM));
    if (!m_impl->loaded) { if (why) *why = "out of memory"; return false; }
    std::memcpy(m_impl->loaded, data, size);
    m_impl->mesh = dtAllocNavMesh();
    if (!m_impl->mesh || dtStatusFailed(m_impl->mesh->init(m_impl->loaded, (int)size, 0))) {
        m_impl->reset();
        if (why) *why = "Detour refused it";
        return false;
    }
    m_impl->query = dtAllocNavMeshQuery();
    if (!m_impl->query || dtStatusFailed(m_impl->query->init(m_impl->mesh, 2048))) {
        m_impl->reset();
        if (why) *why = "the query did not start";
        return false;
    }
    return true;
}

std::vector<uint8_t> NavService::save() const {
    if (!ready()) return {};
    const dtMeshTile* t = static_cast<const dtNavMesh*>(m_impl->mesh)->getTile(0);
    if (!t || !t->data || t->dataSize <= 0) return {};
    return std::vector<uint8_t>(t->data, t->data + t->dataSize);
}

int NavService::polygons() const {
    if (!ready()) return 0;
    const dtMeshTile* t = static_cast<const dtNavMesh*>(m_impl->mesh)->getTile(0);
    return t && t->header ? t->header->polyCount : 0;
}

void NavService::edges(std::vector<float>& out) const {
    out.clear();
    if (!ready()) return;
    const dtMeshTile* t = static_cast<const dtNavMesh*>(m_impl->mesh)->getTile(0);
    if (!t || !t->header) return;
    for (int i = 0; i < t->header->polyCount; ++i) {
        const dtPoly& p = t->polys[i];
        for (int j = 0; j < p.vertCount; ++j) {
            const unsigned short n = p.neis[j];
            if (n && !(n & DT_EXT_LINK) && n - 1 < i) continue;   // drawn from the other side
            const float* a = &t->verts[p.verts[j] * 3];
            const float* b = &t->verts[p.verts[(j + 1) % p.vertCount] * 3];
            out.insert(out.end(), {a[0], a[1], a[2], b[0], b[1], b[2]});
        }
    }
}

// Whether `p` is finite and within the search box's reach of the mesh: no
// point elsewhere can find a polygon, and Detour turns a point into a tile
// index with a float-to-int conversion that is undefined past INT_MAX or for
// NaN (BUG-0264). Within the reach, the index stays small: valid() keeps the
// tile at least a centimetre across.
static bool reachable(const dtNavMesh* mesh, const float p[3]) {
    const dtMeshHeader* h = mesh->getTile(0)->header;
    if (!h) return false;
    for (int a = 0; a < 3; ++a)
        if (!(p[a] >= h->bmin[a] - kSearchExt[a] && p[a] <= h->bmax[a] + kSearchExt[a])) return false;
    return true;
}

bool NavService::projectPoint(const float p[3], float out[3]) const {
    if (!ready() || !reachable(m_impl->mesh, p)) return false;
    dtPolyRef ref = 0;
    const dtStatus s = m_impl->query->findNearestPoly(p, kSearchExt,
                                                      &m_impl->filter, &ref, out);
    return dtStatusSucceed(s) && ref != 0;
}

int NavService::findPath(const float start[3], const float end[3],
                         float* out, int maxPoints) const {
    if (!ready() || maxPoints < 1 || !reachable(m_impl->mesh, start) || !reachable(m_impl->mesh, end)) return 0;
    auto* q = m_impl->query;
    const dtQueryFilter& f = m_impl->filter;

    dtPolyRef startRef = 0, endRef = 0;
    float startPt[3], endPt[3];
    q->findNearestPoly(start, kSearchExt, &f, &startRef, startPt);
    q->findNearestPoly(end,   kSearchExt, &f, &endRef,   endPt);
    if (!startRef || !endRef) return 0;

    dtPolyRef poly[kMaxPolyPath];
    int npoly = 0;
    if (dtStatusFailed(q->findPath(startRef, endRef, startPt, endPt, &f,
                                   poly, &npoly, kMaxPolyPath)) || npoly == 0)
        return 0;

    // Detour caps straight-path at its own array; clamp to the caller's buffer.
    int cap = maxPoints < kMaxPolyPath ? maxPoints : kMaxPolyPath;
    unsigned char sflags[kMaxPolyPath];
    dtPolyRef     srefs[kMaxPolyPath];
    int nstraight = 0;
    if (dtStatusFailed(q->findStraightPath(startPt, endPt, poly, npoly,
                                           out, sflags, srefs, &nstraight, cap, 0)))
        return 0;
    return nstraight;
}

} // namespace nav
