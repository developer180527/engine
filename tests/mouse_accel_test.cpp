// input_ab's acceleration verdict, on made-up strokes (WO-102).
#include "tools/mouse_accel.h"
#include <cstdio>
using namespace mouse_accel;
static int bad = 0;
static void check(const char* what, Verdict got, Verdict want) {
    std::printf("  %s  %s\n", got == want ? "ok   " : "FAIL ", what);
    bad += got != want;
}
int main() {
    check("same counts, different speeds: raw", judge({2000, 4}, {2080, 0.5}), Verdict::Raw);
    check("quick stroke counts double: accelerated", judge({2000, 4}, {4000, 0.5}), Verdict::Accelerated);
    check("quick stroke counts far less: not raw", judge({2000, 4}, {1000, 0.5}), Verdict::Accelerated);
    check("one speed: no verdict", judge({2000, 1}, {2000, 0.8}), Verdict::TooSimilar);
    check("no motion: no verdict", judge({0, 0}, {2000, 0.5}), Verdict::NotEnoughMotion);
    return bad;
}
