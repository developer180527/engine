// cr_libm_test — sin, pow and the rest answer as CORE-MATH does (WO-118, DR-0044).
//
// The platform's maths library gives different last bits on different
// machines (Apple's sinf disagrees with the correctly rounded answer on 1.4%
// of inputs in [-10, 10], its powf(x, 1/2.4) on 0.7% in [0, 1]), so a cook on
// a Mac and on Linux differed. src/core/math/cr_libm.c defines the C library's
// names on CORE-MATH and is linked whole into every program. This checks that
// each name, called as code calls it, gives CORE-MATH's bits: the standard
// names, sin and cos merged into one call, and pow(10, x).
//
// The fixed inputs are ones where Apple's libm is not correctly rounded, so on
// a Mac this fails if the system's functions answer instead.
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>

extern "C" {
int engine_cr_libm_linked(void);
float cr_sinf(float), cr_cosf(float), cr_tanf(float), cr_asinf(float), cr_acosf(float),
      cr_atanf(float), cr_atan2f(float, float), cr_expf(float), cr_exp2f(float), cr_exp10f(float),
      cr_logf(float), cr_log2f(float), cr_log10f(float), cr_powf(float, float), cr_cbrtf(float),
      cr_hypotf(float, float), cr_sinhf(float), cr_coshf(float), cr_tanhf(float);
double cr_sin(double), cr_cos(double), cr_tan(double), cr_asin(double), cr_acos(double),
       cr_atan(double), cr_atan2(double, double), cr_exp(double), cr_exp2(double), cr_exp10(double),
       cr_log(double), cr_log2(double), cr_log10(double), cr_pow(double, double), cr_cbrt(double),
       cr_hypot(double, double), cr_sinh(double), cr_cosh(double), cr_tanh(double);
}

static int g_failures = 0;
#define CHECK(c, ...) do { if(!(c)){std::printf("  FAIL  " __VA_ARGS__);std::printf("\n");++g_failures;} \
                           else {std::printf("  ok    " __VA_ARGS__);std::printf("\n");} } while(0)

#if defined(_MSC_VER)
#  define NOINLINE __declspec(noinline)
#else
#  define NOINLINE __attribute__((noinline))
#endif

template <class T> static bool same(T a, T b) { return std::memcmp(&a, &b, sizeof a) == 0; }

// Inputs through a volatile, so nothing is folded while compiling.
static volatile float  g_lo = -10.0f, g_hi = 10.0f;
static volatile int    g_n = 20000;

template <class Sys, class Cr>
static int sweepF(Sys sys, Cr cr, float lo, float hi, float& bad) {
    int d = 0; const int n = g_n;
    for (int i = 0; i <= n; ++i) {
        const float x = lo + (hi - lo) * (float)i / (float)n;
        if (!same(sys(x), cr(x))) { if (!d) bad = x; ++d; }
    }
    return d;
}
template <class Sys, class Cr>
static int sweepD(Sys sys, Cr cr, double lo, double hi, double& bad) {
    int d = 0; const int n = g_n;
    for (int i = 0; i <= n; ++i) {
        const double x = lo + (hi - lo) * (double)i / (double)n;
        if (!same(sys(x), cr(x))) { if (!d) bad = x; ++d; }
    }
    return d;
}

#define SWEEP_F(name, call, crcall, lo, hi) do { float bad = 0; \
    const int d = sweepF([](float x) { return call; }, [](float x) { return crcall; }, lo, hi, bad); \
    CHECK(d == 0, "%-10s answers as CORE-MATH (%d of %d differ, first at %a)", name, d, (int)g_n + 1, (double)bad); } while (0)
#define SWEEP_D(name, call, crcall, lo, hi) do { double bad = 0; \
    const int d = sweepD([](double x) { return call; }, [](double x) { return crcall; }, lo, hi, bad); \
    CHECK(d == 0, "%-10s answers as CORE-MATH (%d of %d differ, first at %a)", name, d, (int)g_n + 1, bad); } while (0)

// Compiled at -O2 (tests/CMakeLists.txt): the compiler merges these into one
// sincos call (__sincosf_stret on Apple, sincosf in glibc) and turns pow(10, x)
// into exp10, names the code never wrote.
NOINLINE static float  sinPlusCosF(float x)  { return std::sin(x) * 3.0f + std::cos(x); }
NOINLINE static double sinPlusCosD(double x) { return std::sin(x) * 3.0 + std::cos(x); }
NOINLINE static float  tenToF(float x)  { return std::pow(10.0f, x); }
NOINLINE static double tenToD(double x) { return std::pow(10.0, x); }

int main() {
    std::printf("cr_libm_test\n");
    CHECK(engine_cr_libm_linked() == 1, "this program has src/core/math/cr_libm.c linked in");

    // Inputs where Apple's libm is not correctly rounded (found by a sweep).
    { volatile float x = -0x1.3fffc2p+3f; CHECK(same(std::sin((float)x), cr_sinf(x)), "sinf(%a) is correctly rounded", (double)x); }
    { volatile float x = -0x1.3ffd0ep+3f; CHECK(same(std::atan((float)x), cr_atanf(x)), "atanf(%a) is correctly rounded", (double)x); }
    { volatile float x = 0x1.f75104p-14f; CHECK(same(std::pow((float)x, 1.0f / 2.4f), cr_powf(x, 1.0f / 2.4f)),
                                                "powf(%a, 1/2.4), the sRGB curve, is correctly rounded", (double)x); }
    { volatile double x = -0x1.3ffdb4cc25072p+3; CHECK(same(std::sin((double)x), cr_sin(x)), "sin(%a) is correctly rounded", (double)x); }

    const float lo = g_lo, hi = g_hi;
    SWEEP_F("sinf",   std::sin(x),   cr_sinf(x),   lo, hi);
    SWEEP_F("cosf",   std::cos(x),   cr_cosf(x),   lo, hi);
    SWEEP_F("tanf",   std::tan(x),   cr_tanf(x),   -1.5f, 1.5f);
    SWEEP_F("asinf",  std::asin(x),  cr_asinf(x),  -1.0f, 1.0f);
    SWEEP_F("acosf",  std::acos(x),  cr_acosf(x),  -1.0f, 1.0f);
    SWEEP_F("atanf",  std::atan(x),  cr_atanf(x),  lo, hi);
    SWEEP_F("atan2f", std::atan2(x, 0.7f), cr_atan2f(x, 0.7f), lo, hi);
    SWEEP_F("expf",   std::exp(x),   cr_expf(x),   -20.0f, 20.0f);
    SWEEP_F("exp2f",  std::exp2(x),  cr_exp2f(x),  -20.0f, 20.0f);
    SWEEP_F("logf",   std::log(x),   cr_logf(x),   0.001f, 100.0f);
    SWEEP_F("log2f",  std::log2(x),  cr_log2f(x),  0.001f, 100.0f);
    SWEEP_F("log10f", std::log10(x), cr_log10f(x), 0.001f, 100.0f);
    SWEEP_F("powf",   std::pow(x, 2.2f), cr_powf(x, 2.2f), 0.0f, 1.0f);
    SWEEP_F("cbrtf",  std::cbrt(x),  cr_cbrtf(x),  lo, hi);
    SWEEP_F("hypotf", std::hypot(x, 0.3f), cr_hypotf(x, 0.3f), lo, hi);
    SWEEP_F("sinhf",  std::sinh(x),  cr_sinhf(x),  -5.0f, 5.0f);
    SWEEP_F("coshf",  std::cosh(x),  cr_coshf(x),  -5.0f, 5.0f);
    SWEEP_F("tanhf",  std::tanh(x),  cr_tanhf(x),  -5.0f, 5.0f);
    SWEEP_D("sin",    std::sin(x),   cr_sin(x),    lo, hi);
    SWEEP_D("cos",    std::cos(x),   cr_cos(x),    lo, hi);
    SWEEP_D("tan",    std::tan(x),   cr_tan(x),    -1.5, 1.5);
    SWEEP_D("asin",   std::asin(x),  cr_asin(x),   -1.0, 1.0);
    SWEEP_D("acos",   std::acos(x),  cr_acos(x),   -1.0, 1.0);
    SWEEP_D("atan",   std::atan(x),  cr_atan(x),   lo, hi);
    SWEEP_D("atan2",  std::atan2(x, 0.7), cr_atan2(x, 0.7), lo, hi);
    SWEEP_D("exp",    std::exp(x),   cr_exp(x),    -20.0, 20.0);
    SWEEP_D("exp2",   std::exp2(x),  cr_exp2(x),   -20.0, 20.0);
    SWEEP_D("log",    std::log(x),   cr_log(x),    0.001, 100.0);
    SWEEP_D("log2",   std::log2(x),  cr_log2(x),   0.001, 100.0);
    SWEEP_D("log10",  std::log10(x), cr_log10(x),  0.001, 100.0);
    SWEEP_D("pow",    std::pow(x, 2.4), cr_pow(x, 2.4), 0.0, 1.0);
    SWEEP_D("cbrt",   std::cbrt(x),  cr_cbrt(x),   lo, hi);
    SWEEP_D("hypot",  std::hypot(x, 0.3), cr_hypot(x, 0.3), lo, hi);
    SWEEP_D("sinh",   std::sinh(x),  cr_sinh(x),   -5.0, 5.0);
    SWEEP_D("cosh",   std::cosh(x),  cr_cosh(x),   -5.0, 5.0);
    SWEEP_D("tanh",   std::tanh(x),  cr_tanh(x),   -5.0, 5.0);

    // The names the compiler makes up.
    SWEEP_F("sin+cos f", sinPlusCosF(x), cr_sinf(x) * 3.0f + cr_cosf(x), lo, hi);
    SWEEP_D("sin+cos",   sinPlusCosD(x), cr_sin(x) * 3.0 + cr_cos(x),    lo, hi);
    SWEEP_F("10^x f",    tenToF(x),      cr_exp10f(x),  -5.0f, 5.0f);
    SWEEP_D("10^x",      tenToD(x),      cr_exp10(x),   -5.0, 5.0);

    if (g_failures) { std::printf("\ncr_libm_test: %d FAILURE(S)\n", g_failures); return 1; }
    std::printf("\ncr_libm_test: all checks passed\n");
    return 0;
}
