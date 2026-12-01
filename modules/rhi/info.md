---
status: as-built
tier: working
verified: 2026-12-01
covers:
  - modules/rhi/
tests:
  - modules/rhi/tests/rhi_abi_test.c
  - modules/rhi/tests/rhi_header_cxx_test.cpp
  - modules/rhi/tests/install_consumer.cmake
---
# rhi — the graphics substrate, as a library of its own

The explicit, bindless RHI of [`docs/rhi/`](../../docs/rhi/README.md)
(Metal 4 and Vulkan 1.3, tier L), built as a standalone library (DR-0012):
the engine is its first consumer, not its owner.

**What exists today is the shell, and only the shell** (WO-057): its own CMake
project, the C ABI header `include/rhi/rhi.h` (versions, the backend
enumeration, the built-backend query), tests, a sample and an installable
package. No backend is built; the first arrives with G2
([`phases.md`](../../docs/rhi/phases.md)), and `rhi_abi_test`'s last check
changes with it.

## Build it alone

```bash
cmake -S modules/rhi -B build-rhi && cmake --build build-rhi && ctest --test-dir build-rhi
```

`-DRHI_SHARED=ON` builds a shared library exporting only the C ABI
(`RHI_API`, hidden visibility otherwise). Tests and the sample build by
default when this is the top-level project (`RHI_BUILD_TESTS`,
`RHI_BUILD_SAMPLES`).

## What keeps it independent

Each is a check, not a convention:

| Rule | Checked by |
|---|---|
| Needs nothing outside `modules/rhi/`: no engine source, no `third_party/`, no submodule | CI's `rhi-standalone` job (macOS and Linux, static and shared) builds it from a checkout with **no submodules** |
| Includes no engine, bgfx, bx, bimg or `eng/` header; its CMake names no engine target, no `CMAKE_SOURCE_DIR`, no `../` | `engine_audit` RHI-02, not baselinable |
| Engine code includes it only as `<rhi/...>`, never its `src/`; no engine CMake reaches into `modules/rhi/src` or `/include` | `engine_audit` RHI-02 |
| Installs `include/rhi/` and nothing else, and a C-only project builds and runs against the installed package through `find_package(rhi)` | `rhi_install_consumer` |
| The header is C99, includes only `<stdint.h>`, and compiles warning-free (`-Wall -Wextra -Wpedantic -Werror`) from C and C++ with C linkage | `rhi_abi_test`, `rhi_header_cxx_test` |

The engine's ctest runs all of it as one test, `rhi_standalone`
(`ctest --build-and-test` on `modules/rhi`, `unit` lane): the engine does not
`add_subdirectory` the RHI, so it cannot reach it except as a package.

## The C ABI

`include/rhi/rhi.h` is the whole public surface. `RHI_VERSION` is the header's
version, `rhi_version()` the linked library's: a consumer comparing them finds
a header from one release linked against a library from another (the
`rhi_info` sample exits 1 on that). Enum values are ABI and are pinned by
`rhi_header_cxx_test`. C++ is used inside `src/`, never through the header.

## Known limits

- `rhi_backends_built`'s capacity clamp is not exercised while no backend is
  built (a list of zero cannot overflow); the first backend makes it testable.
- The package's version compatibility is `SameMinorVersion` while the major is
  0: any minor release may break the ABI until 1.0.
