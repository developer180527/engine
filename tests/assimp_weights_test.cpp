// assimp_weights_test — the Assimp front end's per-vertex weights.
//
// Straight through imp::assimp::extractBoneWeights, with Assimp's own
// structs: a file format's parser may or may not hand a NaN or an infinity
// on, and the function must not keep one. A NaN fails `weight <= 0`, is kept,
// and the sum it makes is NaN too, so nothing is normalised; an infinity
// normalises to NaN. Either way the scene is refused by checkScene later,
// where a negative or zero weight is simply dropped.
#include "assets/import/frontend_assimp_skeleton.h"

#include <assimp/scene.h>
#include <cmath>
#include <cstdio>
#include <limits>

static int g_failures = 0;
#define CHECK(c, ...) do { if (!(c)) { std::printf("  FAIL  " __VA_ARGS__); std::printf("\n"); ++g_failures; } \
                           else { std::printf("  ok    " __VA_ARGS__); std::printf("\n"); } } while (0)

namespace {
// One vertex weighted by two bones, 0.5 and `bad`.
void check(float bad, const char* what) {
    ::Skeleton skel;
    skel.bones.resize(2);
    skel.bones[0].name = "Hips";
    skel.bones[1].name = "Spine";
    skel.buildBoneMap();
    aiMesh mesh;
    mesh.mNumVertices = 1;
    aiBone hips, spine;
    hips.mName = aiString("Hips");
    spine.mName = aiString("Spine");
    aiVertexWeight wh(0, 0.5f), ws(0, bad);
    hips.mNumWeights = 1; hips.mWeights = &wh;
    spine.mNumWeights = 1; spine.mWeights = &ws;
    aiBone* bones[2] = {&hips, &spine};
    mesh.mNumBones = 2;
    mesh.mBones = bones;
    const auto data = imp::assimp::extractBoneWeights(&mesh, skel);
    const float* w = data[0].weights;
    CHECK(std::isfinite(w[0]) && std::isfinite(w[1]) && std::isfinite(w[2]) && std::isfinite(w[3]) &&
              std::fabs(w[0] + w[1] + w[2] + w[3] - 1.0f) < 1e-6f && data[0].joints[0] == 0,
          "%s weight is dropped, the rest renormalised onto Hips (%g %g %g %g)", what, w[0], w[1], w[2], w[3]);
    // aiMesh and aiBone free these in their destructors: they are the stack's.
    hips.mWeights = spine.mWeights = nullptr;
    hips.mNumWeights = spine.mNumWeights = 0;
    mesh.mBones = nullptr;
    mesh.mNumBones = 0;
}
}  // namespace

int main() {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    std::printf("assimp_weights_test\n");
    check(0.0f, "a zero");
    check(-0.25f, "a negative");
    check(std::nanf(""), "a NaN");
    check(std::numeric_limits<float>::infinity(), "an infinite");
    std::printf(g_failures ? "\nFAILED: %d\n" : "\nall passed\n", g_failures);
    return g_failures ? 1 : 0;
}
