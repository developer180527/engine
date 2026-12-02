---
status: plan
id: WO-063
title: "Small idle-cost bugs: a program reference leaked at shutdown, `engine_cook --help` cooks, boot does work twice"
program: providers
priority: P1
size: S
state: done
done: 2026-12-02
evidence: tests/render_pipeline_test.cpp (testCookedProgramRefsReturned — red at 21 references after 20 draws and 1 left after detach, the editor's exact shutdown message); tests/boot_once_test.cpp (red at 2 input loads); tests/cli_contract_test.cmake (every built CLI tool, --help and --bogus, in an empty directory that must stay empty; every one of the 9 built tools broke it before the fix); engine_host on fps_shooter before/after, three runs each (log below)
depends: []
touches:
  - src/render/shader/shader_library.h
  - src/render/shader/shader_library.cpp
  - src/render/forward_pipeline.h
  - src/render/pipeline/programs.cpp
  - src/render/renderer.h
  - src/render/renderer.cpp
  - src/runtime/runtime_boot.cpp
  - src/tools/cli_args.h
  - src/tools/engine_cook.cpp
  - src/tools/engine_cook_worker.cpp
  - src/tools/engine_project.cpp
  - src/tools/engine_build.cpp
  - src/tools/engine_host.cpp
  - src/tools/engine_player.cpp
  - src/tools/engine_module_probe.cpp
  - src/tools/profiler_frames.cpp
  - src/tools/scene_resave.cpp
  - src/tools/input_ab.cpp
  - tests/render_pipeline_test.cpp
  - tests/boot_once_test.cpp
  - tests/cli_contract_test.cmake
  - tests/CMakeLists.txt
source: review 2026-10-07, items 5 and 6, and "found on the way"
---
## Why
Every run logs `program still referenced at shutdown: standard [metal]` twice: something takes a reference to the standard shader program and never gives it back.

Three smaller things from the same review:
- **`engine_cook --help` runs a real cook.** It does not know `--help`, auto-detects a project from the working directory, and cooks it. On 2026-10-07 it re-cooked a project in another session's folder. Every other tool answers `--help` and refuses unknown options (`engine_build` exits Usage, 2).
- **Boot builds the standard shader program twice**: compiled in, then replaced by the cooked one as soon as the project opens.
- **Boot loads the input contexts twice** (`[Input] 1 context(s) loaded` appears twice in every log).

Boot is 0.32 s, so the last two are about doing work once, not speed. The review also counted about 70 000 allocations during boot, about 56 000 of them freed at once; that is recorded here as a measurement, not a target.

## Done when
- [x] the leaked reference found and released; shutdown logs nothing about referenced programs. A test (or the existing shutdown path under a test) fails if a program is still referenced at shutdown
- [x] `engine_cook --help` prints usage and exits 0 without touching any project; an unknown option exits Usage (2) without cooking; a test covers both
- [x] the same for `engine_project`: `engine_project create --help` created a project in a folder named `--help` (found at the repository root on 2026-11-06, made 2026-09-17). Every CLI tool answers `--help` and refuses an unknown option before it creates, cooks or writes anything; one test runs each tool with `--help` and `--bogus`
- [x] the compiled-in standard program is built only when no cooked one will be used (or, if the project is not known yet at that point, the reason is written down and the cost measured)
- [x] input contexts load once per project open
- [x] boot allocations measured before and after, recorded in the log

## Contract
Nothing: no interface changes.

## Log
- 2026-12-02 — **Closed.**
  - **The leak was two leaks.** `ShaderLibrary::program()` takes a reference
    on every call and had no way to give one back. `ForwardPipeline::onAttach`
    took one on the cooked standard program and `onDetach` never returned it;
    worse, `programFor()` called `program()` on every draw of a material that
    names a shader, so the count grew by one per draw (the test saw 21 after 20
    draws). Now `ShaderLibrary::releaseProgram(path, mask)` exists, the pipeline
    holds one reference per (path, mask) in `m_heldPrograms` and reuses the
    handle, and `onDetach` returns them all.
  - **A third bug behind the "twice" in the message.** `ShaderLibrary::shutdown()`
    destroyed a still-referenced handle and left it in the cache, and the
    destructor calls `shutdown()` again, so the same bgfx handle was destroyed
    twice. Now it drops the leaked references and lets the cache destroy each
    entry once. Covered by a deliberately leaked reference in the same test.
  - **Testing a cooked program headless.** The test device is bgfx's Noop
    backend, which `currentRenderer()` maps to Other, so no variant could ever
    be selected in a test. `ShaderLibrary::overrideRendererForTest(kind)` lets a
    test say Vulkan; the test cooks a `.cshader` from the SPIR-V triangle blobs
    the build already produces (Noop accepts any well-formed bgfx shader binary).
  - **Boot did both things twice for one reason**: `init()` already knows the
    project, but handed it to neither the renderer nor (usefully) the input
    manager, and then `openProject()` did the work again. The runtime now gives
    the renderer the shader cache root before `Renderer::init`, and
    `setShaderCacheRoot` with the root it already has does nothing. The input
    manager's `init` gets no project root; `openProject()` loads `input.json`.
    The renderer half has no headless test (`Renderer::init` refuses a null
    window); its evidence is the `engine_host` log below. A project opened
    later from the editor hub still re-attaches once, as it must.
  - **The CLI contract**, in `tests/cli_contract_test.cmake`: `--help` exits 0
    with usage on stdout, an unknown option exits 2 naming it on stderr, and
    neither writes anything (each tool runs in an empty directory that must stay
    empty). Before: `engine_cook` cooked the project it found from the cwd;
    `engine_player` ran the game; `engine_host` opened a window and scaffolded
    a project called `--help`; `scene_resave` and `profiler_frames` took
    `--bogus` as a project directory (`profiler_frames` exited 0);
    `engine_project`, `engine_build` and `engine_module_probe` called `--help`
    a usage error. Also fixed on the way: `engine_cook <dir>` with no
    `project.json` there fell back to searching from the cwd (and `load()` would
    have created folders in that directory); `engine_project create <dir>
    --name` ignored the missing value. `engine_cook_worker`'s usage exit is 2,
    not 64 (nothing read the 64). `engine_player` skips a `-psn_…` argument,
    which macOS may hand an app launched from Finder. Positional-only tools
    share `src/tools/cli_args.h`.
  - **Measured**, `engine_host fps_shooter --frames 1`, three runs each, all
    three agreeing:

    | | before | after |
    |---|---|---|
    | "standard program" log lines | 2 (compiled-in, then cooked) | 1 (cooked) |
    | `[Input] … context(s) loaded` | 2 | 1 |
    | "still referenced at shutdown" | 2 | 0 |
    | Rendering-tag allocations / frees | 387 / 110 | 323 / 76 |
    | Core-tag allocations | ~100 000 | ~99 650 |
    | boot total | 163–173 ms | 167–177 ms (noise) |

    The ~100 000 Core allocations are the boot figure the review counted at
    70 000; most are freed at once, as it said. That is a measurement, not a
    target, and no work order is opened for it.
