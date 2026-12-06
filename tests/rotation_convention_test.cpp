// ── rotation_convention_test — what a rotation means (BUG-0255) ──────────────
//
// A Transform's rotation is a right-handed unit quaternion in the textbook
// (Hamilton) sense, the one Jolt, glTF and Assimp use: q turns a vector v to
// q v q*, which is bx::mul(v, q). Y is up and a camera looks down -Z, so a turn
// of +90 degrees about Y takes forward (-Z) to -X: counter-clockwise seen from
// above.
//
// The pipeline is row vectors (v' = v M, world = local * parent), so the matrix
// of q is the TRANSPOSE of the column-vector matrix bx::mtxFromQuaternion
// writes. The renderer used bx's matrix as it came, and drew every rotation the
// opposite way from physics: a box turned +45 degrees collided along (1,0,-1)
// and drew along (1,0,1), and a camera turned to face east faced west.
//
// Pure core: no ECS, no GPU.
#include <cmath>
#include <cstdio>
#include <cstdint>

#include <bx/math.h>

#include "core/transform.h"
#include "core/transform_utils.h"

static int g_failures = 0;
#define CHECK(c, ...) do { if(!(c)){std::printf("  FAIL  " __VA_ARGS__);std::printf("\n");++g_failures;} \
                           else {std::printf("  ok    " __VA_ARGS__);std::printf("\n");} } while(0)

static bx::Vec3 rowTimes(const bx::Vec3& v, const float m[16]) {   // v' = v M, no translation
    return {v.x * m[0] + v.y * m[4] + v.z * m[8],
            v.x * m[1] + v.y * m[5] + v.z * m[9],
            v.x * m[2] + v.y * m[6] + v.z * m[10]};
}
static bool near3(const bx::Vec3& a, const bx::Vec3& b, float eps = 1e-5f) {
    return std::fabs(a.x - b.x) < eps && std::fabs(a.y - b.y) < eps && std::fabs(a.z - b.z) < eps;
}
static bool sameRotation(const bx::Quaternion& a, const bx::Quaternion& b, float eps = 1e-5f) {
    const float d = std::fabs(a.x * b.x + a.y * b.y + a.z * b.z + a.w * b.w);   // q and -q are one rotation
    return std::fabs(d - 1.0f) < eps;
}

// A fixed-seed LCG: a failure reproduces.
static uint32_t g_seed = 12345u;
static float rnd() { g_seed = g_seed * 1664525u + 1013904223u; return (float)(g_seed >> 8) / 16777216.0f * 2.0f - 1.0f; }
static bx::Quaternion rndQuat() { return bx::normalize(bx::Quaternion{rnd(), rnd(), rnd(), rnd() + 0.01f}); }

int main() {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    std::printf("rotation_convention_test\n");

    std::printf("-- the sense of a turn --\n");
    {
        Transform t;
        t.rotation = bx::fromAxisAngle({0, 1, 0}, bx::kPiHalf);
        float m[16]; t.getMatrix(m);
        const bx::Vec3 fwd = rowTimes({0, 0, -1}, m);
        CHECK(near3(fwd, {-1, 0, 0}), "+90 about Y turns forward (-Z) to -X (%g %g %g)", fwd.x, fwd.y, fwd.z);
        t.rotation = bx::fromAxisAngle({1, 0, 0}, bx::kPiHalf);
        t.getMatrix(m);
        const bx::Vec3 up = rowTimes({0, 0, -1}, m);
        CHECK(near3(up, {0, 1, 0}), "+90 about X tips forward up to +Y (%g %g %g)", up.x, up.y, up.z);
    }

    std::printf("-- the matrix turns a vector as the quaternion does --\n");
    {
        int bad = 0;
        for (int i = 0; i < 1000; ++i) {
            Transform t;
            t.rotation = rndQuat();
            float m[16]; t.getMatrix(m);
            const bx::Vec3 v{rnd(), rnd(), rnd()};
            if (!near3(rowTimes(v, m), bx::mul(v, t.rotation))) ++bad;
        }
        CHECK(bad == 0, "v * matrix(q) == q v q* over 1000 random turns (%d differ)", bad);
    }

    std::printf("-- a child under a parent turns by parent * child --\n");
    {
        int bad = 0;
        for (int i = 0; i < 1000; ++i) {
            Transform parent, child;
            parent.rotation = rndQuat();
            child.rotation = rndQuat();
            float mp[16], mc[16], world[16];
            parent.getMatrix(mp);
            child.getMatrix(mc);
            bx::mtxMul(world, mc, mp);   // world = local * parent
            const bx::Vec3 v{rnd(), rnd(), rnd()};
            if (!near3(rowTimes(v, world), bx::mul(v, bx::mul(parent.rotation, child.rotation)), 1e-4f)) ++bad;
        }
        CHECK(bad == 0, "the world matrix turns as the Hamilton product parent * child (%d differ)", bad);
    }

    std::printf("-- quatFromMatrix reads back what made the matrix --\n");
    {
        int bad = 0;
        for (int i = 0; i < 1000; ++i) {
            Transform t;
            t.rotation = rndQuat();
            t.scale = {0.5f + std::fabs(rnd()) * 3, 0.5f + std::fabs(rnd()) * 3, 0.5f + std::fabs(rnd()) * 3};
            float m[16]; t.getMatrix(m);
            bx::Vec3 p{0, 0, 0}, s{1, 1, 1}; bx::Quaternion q{0, 0, 0, 1};
            decomposeMatrix(m, p, q, s);
            if (!sameRotation(q, t.rotation, 1e-4f)) ++bad;
        }
        CHECK(bad == 0, "decomposeMatrix(matrix(q)) is q over 1000 random turns and scales (%d differ)", bad);
    }

    if (g_failures) {
        std::printf("\nrotation_convention_test: %d FAILURE(S)\n", g_failures);
        return 1;
    }
    std::printf("\nrotation_convention_test: all passed\n");
    return 0;
}
