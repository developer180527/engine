// ── skin_gather_test — one draw's bones, gathered from the palette (WO-053) ───
//
// render/pipeline/skin_gather.h is what makes a bone map mean what the cook
// says: a vertex's joint i reads the map's i-th bone. Pinned here, with no GPU:
//   - a map gathers palette[map[i]] into slot i, in map order;
//   - no map hands the palette through as it is, cut at one draw's 128;
//   - an entry past the palette uploads the identity, a map past 128 is cut:
//     never a read outside either array.
#include "render/pipeline/skin_gather.h"

#include <cstdio>
#include <vector>

static int g_failures = 0;
#define CHECK(c, ...) do { if (!(c)) { std::printf("  FAIL  " __VA_ARGS__); std::printf("\n"); ++g_failures; } \
                           else { std::printf("  ok    " __VA_ARGS__); std::printf("\n"); } } while (0)

// Bone b's matrix: every element b * 100 + element, so a slot says whose it is.
static std::vector<float> palette(uint32_t bones) {
    std::vector<float> p((size_t)bones * 16);
    for (uint32_t b = 0; b < bones; ++b)
        for (int e = 0; e < 16; ++e) p[(size_t)b * 16 + e] = (float)(b * 100 + e);
    return p;
}
static bool isBone(const float* m, uint32_t b) {
    for (int e = 0; e < 16; ++e) if (m[e] != (float)(b * 100 + e)) return false;
    return true;
}
static bool isIdentity(const float* m) {
    for (int e = 0; e < 16; ++e) if (m[e] != ((e % 5 == 0) ? 1.0f : 0.0f)) return false;
    return true;
}

int main() {
    std::printf("skin_gather_test\n");
    std::vector<float> scratch(skin::kDrawBones * 16, -1.0f);

    const std::vector<float> p300 = palette(300);
    const uint16_t map[] = {299, 4, 150, 4};
    skin::Upload u = skin::gatherBones(p300.data(), 300, map, 4, scratch.data());
    CHECK(u.matrices == scratch.data() && u.count == 4 && isBone(u.matrices, 299) && isBone(u.matrices + 16, 4) &&
          isBone(u.matrices + 32, 150) && isBone(u.matrices + 48, 4),
          "a map gathers palette[map[i]] into slot i, in map order, repeats included");

    const std::vector<float> p40 = palette(40);
    u = skin::gatherBones(p40.data(), 40, nullptr, 0, scratch.data());
    CHECK(u.matrices == p40.data() && u.count == 40, "no map: the palette as it is (%u)", u.count);
    u = skin::gatherBones(p300.data(), 300, nullptr, 0, scratch.data());
    CHECK(u.matrices == p300.data() && u.count == skin::kDrawBones,
          "no map on a skeleton past one draw: cut at %u (%u)", skin::kDrawBones, u.count);

    const uint16_t past[] = {3, 40, 65535};
    u = skin::gatherBones(p40.data(), 40, past, 3, scratch.data());
    CHECK(u.count == 3 && isBone(u.matrices, 3) && isIdentity(u.matrices + 16) && isIdentity(u.matrices + 32),
          "an entry past the palette uploads the identity");

    std::vector<uint16_t> long_(200, 7);
    u = skin::gatherBones(p40.data(), 40, long_.data(), 200, scratch.data());
    CHECK(u.count == skin::kDrawBones && isBone(u.matrices + (skin::kDrawBones - 1) * 16, 7),
          "a map longer than one draw is cut at %u (%u)", skin::kDrawBones, u.count);

    u = skin::gatherBones(nullptr, 0, map, 4, scratch.data());
    CHECK(u.matrices == nullptr && u.count == 0, "no palette: nothing to upload");

    std::printf("skin_gather_test: %d failure(s)\n", g_failures);
    return g_failures ? 1 : 0;
}
