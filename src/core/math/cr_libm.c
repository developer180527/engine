/* cr_libm.c — the platform's maths functions, answered by CORE-MATH (WO-118, DR-0044).
 *
 * sin, cos, pow and the rest come from each platform's own C library (Apple's
 * libm, glibc, Microsoft's UCRT), and none of them promises the same last bit
 * as another: a cook on a Mac and one on Linux differed. CORE-MATH's functions
 * are correctly rounded, so there is one right answer and every machine gives
 * it. This file defines the C library's names on top of them; the build links
 * it whole into every program (src/CMakeLists.txt), so every call in the
 * process, the vendored importers' included, lands here instead of the system's.
 *
 * Besides the standard names, the ones compilers emit on their own:
 *   Apple   __sincosf_stret, __sincos_stret (sin and cos merged), __exp10f,
 *           __exp10 (pow(10, x))
 *   glibc   sincosf, sincos, exp10f, exp10 (GCC merges sin and cos too)
 * A name missing here still reaches the system's function and differs by
 * platform; tests/cr_libm_test.cpp checks that each name here answers as
 * CORE-MATH does. Not covered: long double, and a value the compiler folds
 * from constants while compiling (Clang folds with the build machine's libm).
 */

float cr_sinf(float), cr_cosf(float), cr_tanf(float), cr_asinf(float), cr_acosf(float),
      cr_atanf(float), cr_atan2f(float, float), cr_expf(float), cr_exp2f(float),
      cr_exp10f(float), cr_logf(float), cr_log2f(float), cr_log10f(float),
      cr_powf(float, float), cr_cbrtf(float), cr_hypotf(float, float), cr_sinhf(float),
      cr_coshf(float), cr_tanhf(float);
void  cr_sincosf(float, float*, float*);
double cr_sin(double), cr_cos(double), cr_tan(double), cr_asin(double), cr_acos(double),
       cr_atan(double), cr_atan2(double, double), cr_exp(double), cr_exp2(double),
       cr_exp10(double), cr_log(double), cr_log2(double), cr_log10(double),
       cr_pow(double, double), cr_cbrt(double), cr_hypot(double, double), cr_sinh(double),
       cr_cosh(double), cr_tanh(double);
void   cr_sincos(double, double*, double*);

#if defined(__GNUC__)
#  define CRM_EXPORT __attribute__((visibility("default"), used))
#else
#  define CRM_EXPORT
#endif

#define CRM_F1(n)  CRM_EXPORT float  n##f(float x)            { return cr_##n##f(x); } \
                   CRM_EXPORT double n(double x)              { return cr_##n(x); }
#define CRM_F2(n)  CRM_EXPORT float  n##f(float y, float x)   { return cr_##n##f(y, x); } \
                   CRM_EXPORT double n(double y, double x)    { return cr_##n(y, x); }

CRM_F1(sin)  CRM_F1(cos)  CRM_F1(tan)
CRM_F1(asin) CRM_F1(acos) CRM_F1(atan) CRM_F2(atan2)
CRM_F1(exp)  CRM_F1(exp2) CRM_F1(log)  CRM_F1(log2) CRM_F1(log10)
CRM_F2(pow)  CRM_F1(cbrt)
/* The UCRT's hypotf is an inline function of its header (calling _hypotf,
 * below), and an inline one a C++ file emits beside this definition is two
 * definitions to MSVC's linker (LNK2005). Every other C library has it. */
#if !defined(_WIN32)
CRM_EXPORT float hypotf(float y, float x) { return cr_hypotf(y, x); }
#endif
CRM_EXPORT double hypot(double y, double x) { return cr_hypot(y, x); }
CRM_F1(sinh) CRM_F1(cosh) CRM_F1(tanh)

#if defined(__APPLE__)
struct __float2  { float  __sinval; float  __cosval; };
struct __double2 { double __sinval; double __cosval; };
CRM_EXPORT struct __float2 __sincosf_stret(float x) {
    struct __float2 r; cr_sincosf(x, &r.__sinval, &r.__cosval); return r;
}
CRM_EXPORT struct __double2 __sincos_stret(double x) {
    struct __double2 r; cr_sincos(x, &r.__sinval, &r.__cosval); return r;
}
CRM_EXPORT float  __exp10f(float x)  { return cr_exp10f(x); }
CRM_EXPORT double __exp10(double x)  { return cr_exp10(x); }
#elif defined(_WIN32)
/* The engine links the UCRT as a DLL (/MD), so code compiled by MSVC calls
 * through the import pointer __imp_sinf, not sinf. Defining the pointers here
 * resolves them to the functions above before the linker searches ucrt.lib. */
#define CRM_IMP1(n) float (*__imp_##n##f)(float) = n##f; double (*__imp_##n)(double) = n;
#define CRM_IMP2(n) float (*__imp_##n##f)(float, float) = n##f; \
                    double (*__imp_##n)(double, double) = n;
CRM_IMP1(sin)  CRM_IMP1(cos)  CRM_IMP1(tan)
CRM_IMP1(asin) CRM_IMP1(acos) CRM_IMP1(atan) CRM_IMP2(atan2)
CRM_IMP1(exp)  CRM_IMP1(exp2) CRM_IMP1(log)  CRM_IMP1(log2) CRM_IMP1(log10)
CRM_IMP2(pow)  CRM_IMP1(cbrt)
double (*__imp_hypot)(double, double) = hypot;   /* hypotf: inline, see above */
CRM_IMP1(sinh) CRM_IMP1(cosh) CRM_IMP1(tanh)
/* hypotf is the UCRT header's inline call of _hypotf; _hypot is its other name for hypot. */
float  _hypotf(float y, float x)   { return cr_hypotf(y, x); }
double _hypot(double y, double x)  { return cr_hypot(y, x); }
float  (*__imp__hypotf)(float, float)   = _hypotf;
double (*__imp__hypot)(double, double)  = _hypot;
#elif defined(__linux__)
CRM_EXPORT void   sincosf(float x, float* s, float* c)    { cr_sincosf(x, s, c); }
CRM_EXPORT void   sincos(double x, double* s, double* c)  { cr_sincos(x, s, c); }
CRM_EXPORT float  exp10f(float x)  { return cr_exp10f(x); }
CRM_EXPORT double exp10(double x)  { return cr_exp10(x); }
#else
#error "port: name the maths functions this C library's compilers emit on their own (WO-118)"
#endif

/* Linked whole, so this is never dropped as unused; the test calls it to
 * prove the program it runs in has this file. */
CRM_EXPORT int engine_cr_libm_linked(void) { return 1; }
