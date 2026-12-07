---
status: plan
id: WO-131
title: The editor's Build window runs engine_build as a separate tool process
program: portability
priority: P2
size: M
state: done
depends: [WO-127]
touches:
  - src/editor/libgui/
  - src/core/os/
done: 2026-12-07
evidence: editor_build_window_test, editor_libgui_panels_test (Build Game), os_contract_test
source: owner 2026-12-07 ("the builder should run as a separate process, as a tool")
---
## Why
A build compiles for minutes and runs other people's toolchains (cmake, codesign, Docker). Inside the editor's process a crash or a hang in any of them takes the editor down, and the editor freezes while it waits. `engine_build` is already a tool speaking the Add-on protocol (`include/engine/addon_protocol.h`); the editor has no way to start it.

## Done when
- [x] a child-process API (`engine::os::spawnProcess`, `pollProcess`, `stopProcessTree`: a process group on POSIX, a job object on Windows; `os_contract_test`) that starts a tool without waiting, streams its output, and can stop it (`core/os`), on POSIX and Windows
- [x] File > Build Game… in the libgui editor: the platforms this machine can build, each profile's channels, the output folder; Build starts `engine_build` with `--addon-result`, and the editor keeps running
- [x] the tool's output shown live; the result file read when it exits: verdict, each stage, warnings, the package's path with Reveal
- [x] Stop ends the tool and its children; the editor stays responsive throughout (`editor_libgui_panels_test` drives the window headless: the platforms from the real `engine_build --list-targets`, Build on a stub that hangs, frames drawn while it runs, Stop)
- [x] `editor_build_window_test` runs a stub tool through the window's model (`buildwin::Job`): success, failure, a crash (no result file), garbage in the result file, a hang, and Stop with a grandchild still running
