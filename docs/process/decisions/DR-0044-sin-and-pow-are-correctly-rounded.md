---
status: decided
id: DR-0044
title: sin, pow and the rest are CORE-MATH's, correctly rounded, in every program on every platform
date: 2026-12-04
source:
  - archive:docs/work/WO-118-two-machines-cook-the-same-bytes.md
---

## Decided
WO-118. CORE-MATH (`third_party/core-math`, MIT, pinned) answers the
trigonometric, exponential, logarithmic, power, cbrt, hypot and hyperbolic
functions, float and double. `src/core/math/cr_libm.c` gives them the C
library's names and the ones compilers emit (`__sincosf_stret`, `sincos`,
`exp10`, the UCRT's `__imp_` pointers), and is linked whole into everything
that links `engine_core`, so vendored code calls it too. On Windows clang-cl
(Visual Studio's Clang component, required) builds it; MSVC cannot.
`tests/cr_libm_test.cpp` checks every name.

## Rejected
- **The platform's library**: Apple's is off on 1.4% of `sinf` inputs, 6% of
  `atanf`, 0.7% of `powf(x, 1/2.4)`; glibc and the UCRT differ from both.
- **Keying the cache by platform**: every asset cooks once per platform.
- **`engine::math::sin` in engine code only**: the importers call `std::sin`.
- **A library not correctly rounded**: only correct rounding has one answer.

## Why
A shared cook cache needs the same bytes everywhere. Not covered: Clang
folding `sin(constant)` with the build machine's libm (GCC uses MPFR, which
agrees); MSVC Release vectorizing a loop of `sinf`; long double.

## What would reverse it
A profile where a double function costs a frame in a loop no cook or
simulation runs: that call uses a faster approximation by name.
