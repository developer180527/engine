---
status: plan
id: WO-057
title: The RHI's home — a module that builds, tests and ships without the engine
program: renderer
priority: P1
size: S
state: done
done: 2026-12-01
evidence: rhi_standalone (ctest --build-and-test of modules/rhi alone, its 4 tests including rhi_install_consumer), engine_audit RHI-02 (12 violations each red, 2 legal includes green), CI rhi-standalone (macOS and Linux, static and shared, no submodules)
depends: [WO-056]
touches:
  - docs/rhi/README.md
  - modules/rhi
  - scripts/engine_audit.py
  - tests/CMakeLists.txt
  - .github/workflows/ci.yml
  - docs/process/architecture-audit.md
source: DR-0012 (2026-10-05)
---
## Why
DR-0012 makes the RHI a library for more than this engine. Independence that
is only intended decays: one engine include added to fix one compile error and
it is engine code again. It has to be a build fact from the first commit.

## Done when
- [x] `rhi/` exists with its own CMake project, configurable alone (`cmake -S rhi`), with its own public headers, tests and one sample
- [x] an `engine_audit` rule fails if anything under `rhi/` includes engine, bgfx or bx headers, mutation-checked
- [x] a CI job builds and tests `rhi/` alone on macOS and Linux
- [x] the engine consumes it only through its installed public headers and C ABI
- [x] the repository split trigger is written down (see `docs/rhi/README.md`)

## Contract
Nothing: no engine API changes until G4 ports a pipeline.

## Log
- 2026-12-01 — **Done.**
  - **Where.** `modules/rhi/`, not a top-level `rhi/`: `modules/` is this
    repository's home for self-contained, engine-independent libraries
    (`modules/manifest.md`; assetlib and hid live there), and DR-0012 asks for
    exactly that. Everything the order says of `rhi/` holds of it.
  - **The project** (`modules/rhi/CMakeLists.txt`): configures alone
    (`cmake -S modules/rhi`), static or `RHI_SHARED`, installs `include/rhi/`
    and an exported `rhi::rhi` with `rhiConfig.cmake`. Its CMake uses
    `PROJECT_*` and `CMAKE_CURRENT_*` paths only.
  - **The public header** is the C ABI, C99, including only `<stdint.h>`:
    versions (header and library, so a mismatch is visible), the backend
    enumeration and the built-backend query. That is all that is decided
    before G2; the device, resources and command lists arrive there. No
    backend is built, and `rhi_abi_test` says so in its last check.
  - **Tests:** `rhi_abi_test` (C), `rhi_header_cxx_test` (C++, C linkage,
    ABI enum values), the `rhi_info` sample run as a test, and
    `rhi_install_consumer`: install into a scratch prefix, check only
    `include/rhi/` was installed, then configure, build and run a C-only
    project against the prefix through `find_package(rhi)`. Red with the
    version wrong, a backend misnamed, a phantom backend counted, an internal
    file installed, the header not installed, and the export renamed.
  - **The engine's side.** It does not `add_subdirectory` the RHI. Its
    ctest has `rhi_standalone` (`unit`): `ctest --build-and-test` on
    `modules/rhi`, which runs all of the above in a tree of its own. Until G4
    the engine has nothing to call, and when it does it takes the installed
    package, which RHI-02 enforces.
  - **RHI-02** (`engine_audit`, not baselinable): inside, no include reaches
    outside `modules/rhi/` (engine, bgfx, bx, bimg, `eng/`, a quoted `../`
    path, an angled path that resolves to engine headers) and its CMake names
    no engine target, no `CMAKE_SOURCE_DIR`, no `../`; outside, includes are
    `<rhi/...>` only and no CMake reaches into `modules/rhi/src` or
    `/include`. Mutation-checked: 12 violations, each one new finding and a
    failing `--check`; `<rhi/rhi.h>` from the renderer and `<vector>` inside
    the RHI stay green.
  - **CI:** `rhi-standalone`, macOS and Linux, static then shared, from a
    checkout with `submodules: false`, on every push. Tried locally from a
    `git archive` (empty submodule directories): 4 of 4.
  - **The split trigger** is in `docs/rhi/README.md` "The library's home": a
    second consumer, its own release cadence, or an outside contributor.
