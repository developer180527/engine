---
status: plan
id: WO-157
title: The Windows port — every test on both Windows legs, the editor, and forward-bgfx on Direct3D 12
program: providers
priority: P1
size: L
state: active
depends: []
touches:
  - src/core/os/win32.cpp
  - src/runtime/platform
  - src/render/renderer/device.cpp
  - src/editor/libgui/chrome.h
  - src/tools
  - tests/os_contract_test.cpp
  - .github/workflows/ci.yml
source: the owner, 2026-12-12 ("work on the windows port properly"); CI run 48841765286, the first in which Windows compiled
claimed: 2026-12-12
owner: claude
---
## Why
The C++ first compiled on Windows on 2026-12-11; until then no test had ever run there. Both Windows legs (x64, arm64) then failed 22 unit tests, 13 of them Windows' own. A game cannot ship on a platform whose tests never ran.

## Done when
- [ ] both Windows legs pass the unit lane, with no test skipped for being on Windows. The first run's own failures, each fixed or explained here:
  - forward-bgfx on Direct3D 12: `CreateGraphicsPipelineState` refused (E_INVALIDARG), failing `render_golden_*`, `renderer_driver_test`, `renderer_conformance_bgfx_test`
  - `eng_user_data_dir_test` and the editor's headless tests (`editor_session`, `_gizmo`, `_link`, `_nav`, `_prefab`, `_libgui_panels`) time out at 120 s
  - `os_contract_test`: the child's working directory is spelled another way (`fs::weakly_canonical` against what Windows reports)
  - `cooked_format_conformance`: the shader cook produces no output
  - `cli_bad_input_test`: `profiler_frames` and `scene_resave` exit 1 with nothing on stderr
- [ ] the libgui editor runs on Windows: `editor_smoke` on a Windows leg, and the title bar's drawn buttons (minimise, maximise and restore, close) work (from WO-105)
- [ ] a game packaged by `engine_build` runs from a folder outside the repository
- [ ] the known blockers from the first port attempt (July 2026) checked: Slang's HLSL for shadow sampling in a loop, `dlopen` left in samples, the memory manager's aligned reservations

## Contract
Nothing changes for a game on macOS or Linux.

## Log
- 2026-12-12 first pass, from CI run 48841765286 (both Windows legs failed the same tests). Fixed, to be confirmed by the next run: renderer_driver_test's "the loaded mesh shared" (a sync load keyed `C:\…` apart from the async `C:/…`; the key is `/` only now); os_contract_test's cwd (an 8.3 temp path spelled two ways; compared with `fs::equivalent`); cooked_format_conformance's shader cook (a `\\?\` root joined to `bgfx/…` names no file; manifest paths take the platform's separators); profiler_frames and scene_resave exiting 1 in silence. Made visible, not yet fixed: every test on Windows now prints unbuffered, the CRT reports on stderr instead of a dialog (the likely cause of the silent timeouts in the Debug build), and with `ENGINE_GPU_DEBUG=1` (set on the Windows legs) the D3D12 debug layer says why it refuses a pipeline (`tests/support/win_test_init.cpp`). The pipeline failure, the timeouts and libgui_bgfx_render_test wait on that output.
- 2026-12-12 CI run 48916952295: every Windows test failed to build (win_test_init.cpp's range-for over a braced list, without <initializer_list> in three standalone targets; an array now). Linux: renderer_conformance_bgfx_test still crashes in lavapipe's JIT-compiled shader on the first draw of a cooked cube (checkCookedAssets, never green on Linux since 2026-12-09); the crash step now re-runs it under Vulkan validation. The cook-digest corpus lacked the mesh its scene names (a failed cook since WO-107).
- 2026-12-12 CI run 48919905006: Windows builds and runs; renderer_driver, os_contract, cooked_format and cli_bad_input pass there now. The 120 s timeouts were aborts once a dialog could not hold them: eng_user_data_dir_test and the editor tests pass every check, then their final fs::remove_all throws, so a file the engine opened is still held after shutdown (which one: the next run says, win_test_init.cpp prints an uncaught exception). last_rotor_town_export: kit and project on two drives, relative() empty, project.json named no kit (absolute now). D3D12 refuses every 3D pipeline; its debug layer was asked for but not installed, so the Windows legs now add Graphics Tools. Also fixed: a shipped player without the none renderer failed to link (engRendererNoneProvider, guarded by ENGINE_PROVIDER_RENDERER_NONE); forward-bgfx claimed CAP_EDITOR without CAP_UI in a build with no game UI (the TSan leg).
- 2026-12-12 CI run 48924099993: the D3D12 debug layer installs (Graphics Tools, "Installed"), but bgfx reads its messages only at a frame's end, so the pipeline refusal still came without a reason: `renderer/d3d12_messages.cpp` registers an ID3D12InfoQueue1 callback that prints each error inside the refused call. Every Windows abort was `remove_all` refusing a folder still in use: eng_user_data_dir_test held its pack (`content::mount()` is process-wide and was never cleared; the runtime and `engDestroyEngine` clear it now); the editor tests hold something not yet named, and win_test_init.cpp now lists each file Windows refuses to delete. lavapipe's crash, named by the validation layer: a `.cmat` listing only its base colour left the normal map's descriptor unwritten (VUID-vkCmdDrawIndexed-None-08114); the standard stages a material leaves out get their fallbacks. TSan leg: the conformance test holds a build without game UI to the manifest without `editor` and skips the surface section it has no CAP_SURFACE_TEXTURE for.
- 2026-12-12 CI run 48980317047: Linux, macOS and both sanitizer legs pass. Windows: the editor tests hold `.cache/registry.db` (and -wal, -shm) after `rt.shutdown()`: the runtime closed its asset database only in its destructor; shutdown closes it now, `AssetRegistry::open` closes a previous one first, and `close` finalizes any statement left open (sqlite3_close keeps the file while one is). The D3D12 callback registered but heard nothing: bgfx's storage filter denies the whole STATE_CREATION category, where a refused pipeline is reported; the callback ignores filters now. The lit cube draws on D3D12; the first draw through a material's bind is the one refused. Cook digests compared for the first time (4 legs): `scenes/main.cooked` differs, on one machine too: it records each mesh's cooked file, `meshs/<uuid>.cooked`, and every registry mints its own uuids.
- 2026-12-12 Asset identity, the owner's choice: a new asset's uuid is derived from its project-relative path (scanner.cpp, `uuidFromPath`), a taken one derived again with a counter. Two cooks of the digest corpus now agree byte for byte. WO-144 (committed sidecars) stays open: this is how a first uuid is made, and a sidecar would keep it through moves.
- 2026-12-13 Scheduled run 48999601099 (round 4's code): Linux x64 Clang's `script_torture` passed 240 s in `async_same_key_hammer` (82 s on an M-series Mac). Each `eng.request*` resolved the project folder and its service's folder (`weakly_canonical`) on every call; they are resolved once now, and a bare name not there costs one `lstat`: 22 s. Not Windows, but it fails the same run.
- 2026-12-14 CI run 49038226809: the D3D12 callback named the refused pipeline: `CreateInputLayout` found no `TEXCOORD7..4`. This bgfx gives instance data `TEXCOORD31` down (`BGFX_CONFIG_INSTANCE_DATA_FIRST_TEXCOORD`); `vs_instanced` and `vs_shadow_instanced` declared bgfx's old `TEXCOORD7` down, which D3D matches by name and the other backends never read. Now `TEXCOORD31..28`. Editor tests: `editor_prefab`, `editor_link` and `editor_nav` deleted their project before `rt.shutdown()`; the project hub put new projects in `./Projects` on Windows (it read `HOME`), now `ProjectContext::homeDir()`. The cook-digest compare passes on all four legs. `Parked renderers` (librhi) fails only for want of the `LIBRHI_TOKEN` secret.
- 2026-12-14 CI run 49205044117: **both Windows legs pass their whole unit lane** (278 tests), D3D12 included. Two things left for the first item: (1) the cook digest differs on Windows only, in `scenes/main.cooked`: `CookPipeline` stored a cooked path with `relative(...).string()`, `meshs\<uuid>.cooked` on Windows, and the scene cooker copies it in; now `generic_string()`, checked in `cook_hardening_test`, as are `project.json`'s `assetRoot` and an autorun script's path. (2) Five tests are still not built on Windows: `script_torture`, `native_torture`, `jobs_native_torture` (the runner reads memory with `ps` and kills with POSIX signals), `eng_client_absent_race_test` (pthreads) and `guide_kit_steps` (a kit as a `.so`).
- 2026-12-15 CI run 49354485038: every leg that ran is green, Windows and the cook digest included (macOS and ASan/UBSan were not given a runner). The five tests not built on Windows now are: `script_torture`, `native_torture` and `jobs_native_torture` ask the OS through `scripts/torture_proc.py` (memory by `K32GetProcessMemoryInfo`, a crash by its NTSTATUS, home in `USERPROFILE`); `eng_client_absent_race_test` runs on Win32 threads; `guide_kit_steps` builds the guide's kit as a `.dll`, its commands in PowerShell as `docs/START.md` now tells a Windows reader (`$PWD` quoted, no `Debug` folder). No test in `tests/CMakeLists.txt` is left out for being on Windows.
- 2026-12-15 CI run 49366336494 (Windows x64 and GLFW Windows): `eng_client_absent_race_test`, `guide_kit_steps` and `native_torture` pass on Windows. Four cases overflowed the main thread's stack, there alone: `runaway_coroutine_nesting`, `runaway_recursion_gsub` (Lua's deep C recursion), `main_pump_nested_1000` and `run_wait_chain`. A Windows executable's main thread has 1 MB unless linked for more; the engine gives each of its own threads 8 MB, a main thread's size elsewhere (`kStackBytes`). `engine_core` now links every executable with `/STACK:8388608` on Windows.
