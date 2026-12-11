---
status: plan
id: WO-021
title: "`os::` layer in core — one file per OS family"
program: portability
priority: P2
size: L
state: todo
depends: [WO-006, WO-005, WO-156]
new-contracts: [os-services]
touches:
  - src/core
  - src/editor/panels/asset_browser/actions.h
  - src/tools
  - src/project/project_context.h
  - src/assets/asset_path.h
  - src/core/frame_arena.h
  - src/runtime/module_loader.h
  - modules/assetlib/src
  - include/engine/addon_protocol.h
source: review 2026-09-29 P2, P4, P5; platform audit 2026-10-07 (and its follow-up the same day)
transition: true
---
## Why
OS calls are scattered across memory, threads, module loading, process spawning, paths and editor tools.

A port should be one directory: `src/core/os/<family>/`.

## Done when
- [ ] `os::` covers: memory reserve/commit/release and aligned allocation, thread priority, dynamic libraries, process spawning, executable path and user directories, reveal in file manager
- [x] posix, apple and win32 implementations; `mem.cpp`, `thread_qos.cpp`, `module_loader.h`, the cook workers and `engine_build` call `os::` only
- [ ] one contract test suite that runs on every CI platform
- [ ] providers too (DR-0046): OS-01 and OS-02 cover `modules/` and `src/editor/`, their OS checks moved into `engine::os`, and a provider gets OS services from the host's table; a vendored library's own OS code is hooked where it allows (allocators, threads, logging)
- [x] no OS header reaches a public or widely included header: `frame_arena.h`, `module_loader.h`, `project_context.h` and `asset_path.h` include `os::` declarations only, and the OS headers live in the per-family `.cpp` files (audit 2026-10-07: these four put `<windows.h>`/`<dlfcn.h>`/`<unistd.h>` into every file that includes them)
- [ ] no OS header reaches an INSTALLED SDK header: `include/engine/addon_protocol.h` includes `<io.h>` on Windows (for `_setmode`), so every kit author gets it. The binary-mode switch moves behind `os::` or into a .cpp (found 2026-10-07)
- [ ] `modules/assetlib` is in scope (`task_graph.cpp`, `ddc/fs_util.cpp`, `store.cpp`, `hash.cpp`, `gc.cpp`, `cook/dispatch.cpp`, `result_file.cpp`). It is a separate module that must not include engine core, so the decision is written down first: either `os::` is its own small library both link, or assetlib keeps its own per-family files like `worker_posix.cpp`/`worker_win32.cpp` already do
- [ ] OS-01's scope widens from `src/core` + `src/runtime` to all of `src/` (minus the vendored `src/editor/imgui/` backend) with zero findings. On 2026-09-30 that meant 22 bare `#else`s in 11 files: `shaderc_invoke.cpp` ×3, `engine_cook_worker.cpp` ×3, `miniaudio_provider.cpp`, `asset_browser/actions.h`, `terminal/model.h`, `project_context.h`, `engine_build.cpp`, plus `shader_blobs.h`, `device.cpp` and `output.cpp`, which belong to WO-024 (backend choice)
- [ ] cooking is written down as desktop-only (P4), as a decision, not an accident

## Contract
Nothing: **stub** per function on an OS without it: returns `NotSupported`, logged once per function. Examples: dynamic libraries on a console, reveal in file manager on a server.

**null** for the headless server: `revealInFileManager` is a no-op returning false.

No function silently succeeds.

## Log
- 2026-12-05: `src/core/os/` (`os_memory.h`, `os_system.h`; `posix.cpp`, `apple.cpp`, `linux.cpp`, `win32.cpp`, and `port.cpp`'s `#error`s) holds memory, the allocator's lock, libraries, this process, child processes, threads with a stack size, QoS and sleep. Audit rule OS-02 keeps every other OS header out of `src/` and `include/` (proved red with `<pthread.h>` in `jobs_native.cpp`); `os_contract_test` checks each function, running itself as the child. Open: user directories, reveal in file manager, `addon_protocol.h`'s `<io.h>` (allowed by name), assetlib, and a run on the Windows and Linux legs.
