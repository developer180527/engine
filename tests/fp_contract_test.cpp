// fp_contract_test — the build does not fuse a*b + c (WO-118, DR-0043).
//
// A cooked file is shared between machines through the cook cache, so every
// machine must compute the same floats. Clang and GCC fuse `a*b + c` into one
// FMA instruction by default where the target has one (every arm64, not
// baseline x86-64), which rounds once instead of twice. The top-level
// CMakeLists turns that off for every target; this checks it reached compiled
// code. The inputs make the two roundings differ: fused gives 2^-46, unfused 0.
//
// On a target with no FMA (baseline x86-64) the compiler cannot fuse, so this
// passes either way there; the arm64 legs are the ones it guards.
#include <cmath>
#include <cstdio>

namespace {
volatile float g_a = 1.0f + 0x1p-23f;   // volatile: no constant folding
volatile float g_b = 1.0f - 0x1p-23f;
volatile float g_c = -1.0f;

float sameExpression(float a, float b, float c) { return a * b + c; }
}  // namespace

int main() {
    const float a = g_a, b = g_b, c = g_c;
    const float product = a * b;               // rounded on its own: exactly 1
    volatile float split = product;
    const float twoRoundings = split + c;      // 0
    const float fused = std::fma(a, b, c);     // -2^-46
    const float got = sameExpression(a, b, c);
    std::printf("fp_contract_test: a*b + c = %a (two roundings %a, fused %a)\n", got, twoRoundings, fused);
    if (fused == twoRoundings) {
        std::printf("  FAIL  the inputs do not separate the two roundings: nothing was tested\n");
        return 1;
    }
    if (got != twoRoundings) {
        std::printf("  FAIL  a*b + c was fused into one FMA: build with -ffp-contract=off\n");
        return 1;
    }
    std::printf("  ok    a*b + c is a multiply and an add, rounded twice, as on every machine\n");
    return 0;
}
