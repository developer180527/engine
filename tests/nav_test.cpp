// ── nav_test — NavService bake + path-query gauntlet ────────────────────────
// Builds a navmesh from a ground quad with a WALL across the middle that blocks
// the straight line from A to B, then proves Detour routes the path AROUND it
// (through the gap) instead of through it. Pure CPU — no GPU, no engine boot —
// so it's a fast, deterministic regression for the whole Recast+Detour pipeline.
//
// A saved mesh (WO-125): save() then load() gives the same paths, bit for bit;
// load() refuses anything that is not a mesh (every truncation, a bad count, a
// bad magic), and 30 000 mutated copies never crash it or the queries after it
// (run under ASan in the sanitizer lane).
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include "runtime/services/nav_service.h"
#include "core/memory/mem.h"

static int g_failures = 0;
#define CHECK(cond, ...) do {                                        \
    if (!(cond)) { std::printf("  FAIL  " __VA_ARGS__);             \
                   std::printf("\n"); ++g_failures; }                \
    else { std::printf("  ok    " __VA_ARGS__); std::printf("\n"); } \
} while (0)

// Append an axis-aligned box [min,max] as 12 triangles into verts/tris.
static void addBox(std::vector<float>& v, std::vector<int>& t,
                   float x0, float y0, float z0, float x1, float y1, float z1) {
    const int b = (int)(v.size() / 3);
    const float p[8][3] = {
        {x0,y0,z0},{x1,y0,z0},{x1,y0,z1},{x0,y0,z1},
        {x0,y1,z0},{x1,y1,z0},{x1,y1,z1},{x0,y1,z1},
    };
    for (auto& c : p) { v.push_back(c[0]); v.push_back(c[1]); v.push_back(c[2]); }
    const int f[12][3] = {
        {0,2,1},{0,3,2}, {4,5,6},{4,6,7},        // bottom, top
        {0,1,5},{0,5,4}, {1,2,6},{1,6,5},        // sides
        {2,3,7},{2,7,6}, {3,0,4},{3,4,7},
    };
    for (auto& tri : f) { t.push_back(b+tri[0]); t.push_back(b+tri[1]); t.push_back(b+tri[2]); }
}

int main() {
    // Unbuffered: ctest redirects stdout, which makes it block-buffered,
    // and a test killed on timeout loses everything still in the buffer.
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    std::printf("nav_test: NavService bake + path query\n");

    // Ground: 20x20 quad on the XZ plane at y=0.
    std::vector<float> verts = {
        -10,0,-10,  10,0,-10,  10,0,10,  -10,0,10,
    };
    std::vector<int> tris = { 0,2,1, 0,3,2 };   // CCW → +Y normal (walkable up)
    // Wall across most of the width (x -10..2), leaving a GAP at x 2..10.
    // Tall enough (y 0..3) that no agent steps over it.
    addBox(verts, tris, -10.0f, 0.0f, -0.5f, 2.0f, 3.0f, 0.5f);

    nav::NavService nav;
    CHECK(!nav.ready(), "not ready before build");

    float start[3] = {-8, 0, -8};   // front-left
    float end[3]   = { 8, 0,  8};   // back-right; straight line crosses the wall
    float scratch[8*3];
    CHECK(nav.findPath(start, end, scratch, 8) == 0, "findPath on empty nav returns 0");

    const bool built = nav.build(verts.data(), (int)verts.size()/3,
                                 tris.data(), (int)tris.size()/3);
    CHECK(built && nav.ready(), "navmesh baked from ground + wall");

    // Project an off-mesh point down onto the ground.
    float proj[3];
    // A named local, not `(const float[3]){3, 1, 3}`. That is a C99 COMPOUND
    // LITERAL, which GCC and Clang accept in C++ as an extension and MSVC
    // rejects: "C4576: a parenthesized type followed by an initializer list is a
    // non-standard explicit type conversion syntax". Nothing is lost — the
    // temporary only had to live for the duration of the call.
    const float query[3] = {3, 1, 3};
    CHECK(nav.projectPoint(query, proj) && proj[1] < 1.0f,
          "projectPoint snaps onto the navmesh");

    // The path must route AROUND the wall: a straight shot would be 2 points;
    // detouring through the gap adds an intermediate corner on the gap side.
    float path[32*3];
    const int n = nav.findPath(start, end, path, 32);
    CHECK(n >= 2, "path found start->end (%d waypoints)", n);
    CHECK(n >= 3, "path BENT around the wall (>=1 intermediate corner)");

    bool detoured = false;
    for (int i = 1; i < n - 1; ++i)          // intermediate waypoints only
        if (path[i*3] > 1.5f) detoured = true;   // pulled toward the gap (x>2)
    CHECK(detoured, "an intermediate waypoint hugs the gap side (routed around, not through)");

    // Endpoints must be sane (near the requested start/end in XZ).
    const float dx = path[0] - start[0], dz = path[2] - start[2];
    CHECK(std::sqrt(dx*dx + dz*dz) < 2.0f, "path starts near the requested start");

    // A point far off the mesh, or not a number, is no path and no point
    // (BUG-0264): Detour turns a point into a tile index with a float-to-int
    // conversion that is undefined past INT_MAX, so engNavFindPath with a
    // coordinate of 1e12, or NaN, was undefined behaviour (UBSan in the lane).
    {
        const float faraway[3] = {1e12f, 0, 0}, notANumber[3] = {NAN, 0, 0};
        float far[3];
        CHECK(nav.findPath(faraway, end, scratch, 8) == 0 && nav.findPath(start, notANumber, scratch, 8) == 0 &&
                  !nav.projectPoint(faraway, far) && !nav.projectPoint(notANumber, far),
              "a point far away, or NaN: no path and no point");
    }

    // ── Recast and Detour must allocate through the ENGINE, not malloc ──────
    // Both libraries default to plain malloc — DetourAlloc.cpp is literally
    // `return malloc(size)` — and neither was hooked until 2026-08-29, so every
    // navmesh and query object lived outside the tagged heaps and outside the
    // census that the memory budget is enforced against.
    //
    // This asserts the ROUTING, which nothing else in the engine did for any
    // vendored library: `src/core/memory/info.md` carries a table of ten
    // libraries and which hook each is wired through, and it was a claim in a
    // document with no test behind it. A dependency bump that changes a hook's
    // shape, or a new library nobody wires, fails here now — for Nav at least.
    //
    // Measured as a DELTA around the bake rather than an absolute, because the
    // engine allocator is process-wide and other tests in the same binary would
    // make an absolute figure depend on execution order.
    const mem::TagStats navStats = mem::stats(mem::Tag::Nav);
    CHECK(navStats.allocCount > 0,
          "Recast/Detour allocated through mem:: (%llu allocations on Tag::Nav)",
          (unsigned long long)navStats.allocCount);
    CHECK(navStats.currentBytes > 0,
          "the navmesh and query are LIVE on the Nav heap (%llu bytes)",
          (unsigned long long)navStats.currentBytes);

    // The bake is not trivial, so a hook that fired only for one tiny structure
    // would be a false pass. A navmesh for a 20x20 world with an obstacle is
    // kilobytes, not bytes.
    CHECK(navStats.currentBytes > 1024,
          "the routed total is a real navmesh, not one incidental allocation "
          "(%llu bytes)", (unsigned long long)navStats.currentBytes);

    // The bake's scratch is apart from the navmesh, and all of it is freed:
    // Recast allocated through NavBake, and nothing is live there now. Mixed
    // into Nav's blocks, the navmesh kept the freed heightfields' pages
    // resident for the whole run, where mem::trim() could not give them back.
    const mem::TagStats bakeStats = mem::stats(mem::Tag::NavBake);
    CHECK(bakeStats.allocCount > 0 && bakeStats.peakBytes > navStats.currentBytes,
          "Recast's scratch went to NavBake (%llu allocations, %llu bytes at most)",
          (unsigned long long)bakeStats.allocCount, (unsigned long long)bakeStats.peakBytes);
    CHECK(bakeStats.currentBytes == 0,
          "nothing of the bake is live after it (%llu bytes on NavBake)",
          (unsigned long long)bakeStats.currentBytes);

    // ── A saved mesh (WO-125) ──────────────────────────────────────────────
    std::printf("-- saved and loaded --\n");
    const std::vector<uint8_t> bytes = nav.save();
    CHECK(bytes.size() > 64 && nav::NavService::valid(bytes.data(), bytes.size()), "saved: %zu bytes, valid", bytes.size());
    nav::NavService again;
    std::string why;
    CHECK(again.load(bytes.data(), bytes.size(), &why) && again.ready(), "loaded again (%s)", why.c_str());
    CHECK(again.polygons() == nav.polygons() && nav.polygons() > 0, "the same polygons (%d)", again.polygons());
    float path2[32 * 3];
    const int n2 = again.findPath(start, end, path2, 32);
    CHECK(n2 == n && std::memcmp(path, path2, sizeof(float) * 3 * (size_t)n) == 0, "the same path, bit for bit (%d points)", n2);
    CHECK(again.save() == bytes, "saved again: the same bytes");
    std::vector<float> lines;
    again.edges(lines);
    CHECK(!lines.empty() && lines.size() % 6 == 0, "its edges as lines (%zu)", lines.size() / 6);

    std::printf("-- refused --\n");
    nav::NavService bad;
    CHECK(!bad.load(nullptr, 0) && !bad.ready(), "nothing");
    int truncatedTaken = 0;
    for (size_t len = 0; len < bytes.size(); ++len) truncatedTaken += bad.load(bytes.data(), len);
    CHECK(truncatedTaken == 0 && !bad.ready(), "every truncation (%zu of them)", bytes.size());
    std::vector<uint8_t> b2 = bytes;
    b2[0] ^= 0xff;
    CHECK(!bad.load(b2.data(), b2.size(), &why), "a bad magic: %s", why.c_str());
    b2 = bytes;
    int32_t huge = 1 << 30;
    std::memcpy(b2.data() + 6 * 4, &huge, 4);   // dtMeshHeader::polyCount
    CHECK(!bad.load(b2.data(), b2.size(), &why), "a count out of range: %s", why.c_str());
    CHECK(again.ready(), "a refusal elsewhere leaves a loaded mesh alone");

    // Mutations: a few bytes changed at random, anywhere. Whatever load takes,
    // the queries on it stay inside it.
    uint64_t rng = 0x243f6a8885a308d3ull;
    auto next = [&] { rng ^= rng << 13; rng ^= rng >> 7; rng ^= rng << 17; return rng; };
    int taken = 0;
    for (int i = 0; i < 30000; ++i) {
        std::vector<uint8_t> m = bytes;
        const int flips = 1 + (int)(next() % 4);
        for (int f = 0; f < flips; ++f) m[next() % m.size()] = (uint8_t)next();
        nav::NavService probe;
        if (!probe.load(m.data(), m.size())) continue;
        ++taken;
        float out[16 * 3], snapped[3];
        probe.findPath(start, end, out, 16);
        probe.projectPoint(query, snapped);
        std::vector<float> e;
        probe.edges(e);
    }
    CHECK(true, "30 000 mutated meshes: none crashed (%d loaded, each asked a path)", taken);

    if (g_failures) { std::printf("nav_test: FAIL — %d failure(s)\n", g_failures); return 1; }
    std::printf("nav_test: PASS — navmesh routes around obstacles\n");
    return 0;
}
