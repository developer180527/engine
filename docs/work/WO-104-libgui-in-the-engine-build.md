---
status: plan
id: WO-104
title: libgui in the engine build — pinned, built by cargo through CMake, on every CI leg
program: providers
priority: P2
size: M
state: done
done: 2026-12-05
evidence: CI run 47488184528 (f4f683b), libgui_abi_test and editor_libgui_render_test green on all 8 editor legs (Linux x64 GCC/Clang, Linux arm64, Windows x64/arm64 MSVC, macOS arm64, GLFW Linux/Windows); cmake/EngineLibgui.cmake; tests/editor_libgui_conformance_test.cpp (local, GPU)
depends: []
touches:
  - CMakeLists.txt
  - .gitmodules
  - .github/workflows/ci.yml
  - src/editor/CMakeLists.txt
  - cmake/EngineLibgui.cmake
  - src/editor/libgui/
  - tests/libgui_abi_test.c
  - tests/editor_libgui_render_test.cpp
  - tests/editor_libgui_conformance_test.cpp
source: owner, 2026-12-02 (editor to libgui); the two existing libgui front ends, read 2026-12-02
---
## Why
libgui reaches the engine today only through two untracked front ends. Neither is a build anyone else can reproduce:
- **`experiments/libgui_sandbox`** (gitignored through `.git/info/exclude`). It builds `experiments/libgui` (a clone, at 017ac12 on 2026-12-02) through libgui's own `crates/libgui_c` CMake package and draws with `libgui_bgfx.cpp`. It is about 2 400 lines and covers most of the editor's panels (WO-105). Building it is `-DENGINE_EXPERIMENT_LIBGUI=ON`.
- **`~/Developer/engine-experiment/engine`**, a checkout of this repository at 86ebfce (2026-09-17, 192 commits behind `main`) with the port uncommitted. It wraps libgui in a private Rust crate, `modules/gui` (`engine_gui`, its own 378-line C header, ABI 2), and links that crate into the editor behind `ENGINE_UI=libgui`. Its `Cargo.toml` patches libgui to the owner's working checkout (`../../../../libgui`), which has uncommitted changes.

Neither can go into CI as it stands. One builds from a clone outside the repository; the other builds from a working tree on one machine. The editor (WO-105) and game UI (WO-067) both need libgui as an ordinary, pinned dependency first.

**Which C ABI:** libgui's own `libgui_c`, as the sandbox uses, not the port's `engine_gui`. `libgui_c` is maintained in libgui beside the contract it describes. It ships a CMake package and a C++ wrapper (`libgui::Ui`). It already has the dock, tool windows, tables and code views the editor needs. `engine_gui` was a narrower wrapper, written in September before `libgui_c` existed in this form. From the port, keep the ideas, not the crate: the triangle path and the 28-float vertex (bgfx instance data stops at five vec4s and libgui needs six), and the boundary rules (`panic = "abort"` in both profiles, versioned init, borrowed buffers).

## Done when
- [x] libgui is pinned at a commit the repository names: a `third_party/libgui` submodule, or a cargo git dependency with `rev =`. The choice is recorded. There is no `[patch]` to a path outside the repository. Local co-development uses an opt-in override documented here.
- [x] CMake finds cargo and builds `libgui_c` for the configured build type (multi-config generators included, or their gap recorded). A build without cargo fails configure on an editor build, by name, and does not fall back silently.
- [x] every CI leg that builds the editor installs a pinned Rust toolchain. The added build time and binary size are measured and recorded here.
- [x] the libgui renderer (`libgui_bgfx.cpp`) moves into a tracked directory under `src/editor/`. At init it checks `libgui_contract_version()` against the shader it was ported from, and refuses a mismatch, by name.
- [x] a ctest calls libgui's C ABI from C (one frame laid out, one button hit) on every leg. A broken link or ABI fails there, not in the editor.
- [x] `ENGINE_EXPERIMENT_LIBGUI` and the sandbox's own CMake wiring are gone or point at the pinned copy, so there is one libgui in the build.

## Contract
Nothing public. Editor builds gain a Rust toolchain requirement, recorded in the build docs. A runtime-only or shipping build (`ENGINE_BUILD_EDITOR=OFF`) needs no cargo until WO-067 gives games UI.

## Log
- 2026-12-05: pinned as the submodule `third_party/libgui` at 017ac12 (on GitHub), not a cargo git dependency: the C side needs the header and font from the same commit. `cmake/EngineLibgui.cmake` runs `cargo build --locked` into the build directory; `-DENGINE_LIBGUI_DIR=` points one build at a working checkout. No cargo, or `ENGINE_WITH_RUST=OFF`, stops an editor configure by name. Multi-config (Ninja Multi-Config, tried): Debug and Release each link their own profile, but building either compiles both. CI pins Rust 1.99.1 (`RUST_TOOLCHAIN`). Measured on an M4 Pro: a clean `libgui_c` build takes 10 s release, 8 s debug, 6 s after a one-file change; the release staticlib is 25 MB, and linked into a stripped executable it adds 3.9 MB (the editor is 43 MB). The renderer is in `src/editor/libgui`, with three tests: the C ABI from C, the renderer's checks, and every libgui scene on the GPU against libgui's CPU reference, plus each scene cut into chunks. Review fixes: atlas textures are per Ui (two windows with their own fonts both reach version 5 with different glyphs; one cache drew B's text with A's), and a Ui the renderer has not been given is refused. Open: the first CI run, every leg, Windows linking libgui beside CORE-MATH.
- 2026-12-05: the first CI run (6781299) failed both Windows legs before libgui compiled: cargo linked its dependencies' build scripts with Git for Windows' `link.exe` (coreutils), first on the bash step's PATH. modules/net never met it, because a staticlib links nothing. `EngineLibgui.cmake` now passes CMake's linker, by full path, as `CARGO_TARGET_<host>_LINKER` (a bogus one there fails every build script here, so cargo uses it for them).
- 2026-12-05: f4f683b's CI run (47488184528) is green on every leg. `libgui_abi_test` and `editor_libgui_render_test` passed on all eight legs that build the editor: Linux x64 GCC and Clang, Linux arm64, Windows x64 and arm64 (MSVC, with CMake's linker passed to cargo), macOS arm64, and the GLFW legs on Linux and Windows. The sanitizer legs do not build the editor. Done; the build time and size above are the M4 Pro's, measured at a clean build.
