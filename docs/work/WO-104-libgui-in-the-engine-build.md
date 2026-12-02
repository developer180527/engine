---
status: plan
id: WO-104
title: libgui in the engine build — pinned, built by cargo through CMake, on every CI leg
program: providers
priority: P2
size: M
state: todo
depends: []
touches:
  - CMakeLists.txt
  - .gitmodules
  - .github/workflows/ci.yml
  - src/editor/CMakeLists.txt
source: owner, 2026-12-02 (editor to libgui); the two existing libgui front ends, read 2026-12-02
---
## Why
libgui reaches the engine today only through two untracked front ends. Neither is a build anyone else can reproduce:
- **`experiments/libgui_sandbox`** (gitignored through `.git/info/exclude`). It builds `experiments/libgui` (a clone, at 017ac12 on 2026-12-02) through libgui's own `crates/libgui_c` CMake package and draws with `libgui_bgfx.cpp`. It is about 2 400 lines and covers most of the editor's panels (WO-105). Building it is `-DENGINE_EXPERIMENT_LIBGUI=ON`.
- **`~/Developer/engine-experiment/engine`**, a checkout of this repository at 86ebfce (2026-09-17, 192 commits behind `main`) with the port uncommitted. It wraps libgui in a private Rust crate, `modules/gui` (`engine_gui`, its own 378-line C header, ABI 2), and links that crate into the editor behind `ENGINE_UI=libgui`. Its `Cargo.toml` patches libgui to the owner's working checkout (`../../../../libgui`), which has uncommitted changes.

Neither can go into CI as it stands. One builds from a clone outside the repository; the other builds from a working tree on one machine. The editor (WO-105) and game UI (WO-067) both need libgui as an ordinary, pinned dependency first.

**Which C ABI:** libgui's own `libgui_c`, as the sandbox uses, not the port's `engine_gui`. `libgui_c` is maintained in libgui beside the contract it describes. It ships a CMake package and a C++ wrapper (`libgui::Ui`). It already has the dock, tool windows, tables and code views the editor needs. `engine_gui` was a narrower wrapper, written in September before `libgui_c` existed in this form. From the port, keep the ideas, not the crate: the triangle path and the 28-float vertex (bgfx instance data stops at five vec4s and libgui needs six), and the boundary rules (`panic = "abort"` in both profiles, versioned init, borrowed buffers).

## Done when
- [ ] libgui is pinned at a commit the repository names: a `third_party/libgui` submodule, or a cargo git dependency with `rev =`. The choice is recorded. There is no `[patch]` to a path outside the repository. Local co-development uses an opt-in override documented here.
- [ ] CMake finds cargo and builds `libgui_c` for the configured build type (multi-config generators included, or their gap recorded). A build without cargo fails configure on an editor build, by name, and does not fall back silently.
- [ ] every CI leg that builds the editor installs a pinned Rust toolchain. The added build time and binary size are measured and recorded here.
- [ ] the libgui renderer (`libgui_bgfx.cpp`) moves into a tracked directory under `src/editor/`. At init it checks `libgui_contract_version()` against the shader it was ported from, and refuses a mismatch, by name.
- [ ] a ctest calls libgui's C ABI from C (one frame laid out, one button hit) on every leg. A broken link or ABI fails there, not in the editor.
- [ ] `ENGINE_EXPERIMENT_LIBGUI` and the sandbox's own CMake wiring are gone or point at the pinned copy, so there is one libgui in the build.

## Contract
Nothing public. Editor builds gain a Rust toolchain requirement, recorded in the build docs. A runtime-only or shipping build (`ENGINE_BUILD_EDITOR=OFF`) needs no cargo until WO-067 gives games UI.
