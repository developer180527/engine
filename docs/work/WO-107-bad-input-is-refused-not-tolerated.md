---
status: plan
id: WO-107
title: Bad input is refused by name, not tolerated in silence
program: process
priority: P1
size: M
state: todo
depends: []
touches:
  - src/project/project_context.h
  - src/project/project_scaffold.cpp
  - src/runtime/kit_host.h
  - src/tools/engine_cook.cpp
  - src/tools/engine_player.cpp
  - src/tools/engine_host.cpp
  - src/tools/engine_cook_worker.cpp
  - src/tools/engine_module_probe.cpp
  - tests/import_digest.cpp
  - src/assets/cookers/cook_service.cpp
  - src/core/logger.h
  - modules/assetlib/src/registry/scanner.cpp
source: adversarial error-handling pass, 2026-12-03 (BUG-0116, BUG-0117, BUG-0118 fixed the crashes; this is what was left)
---
## Why
The 2026-12-03 pass fed the engine about a thousand bad inputs. The crashes, hangs and undefined behaviour were fixed under BUG-0116..0118. What is left does not crash: the engine accepts bad input and carries on as if it were fine. A program that does that is harder to debug than one that stops, because the failure shows up later and somewhere else. Each item below was reproduced; the repro scripts were in the session scratchpad, and each item here carries enough to rebuild its repro.

## Done when
- [ ] **project.json.** A project.json that is empty, not JSON, not an object, or has a field of the wrong type refuses to start, naming the file and the key. Today `ProjectContext::load` catches everything (since BUG-0118 it at least logs). One wrong-typed key, e.g. `"version": "2"` or `"maxFps": "60"`, silently drops every key after it: kits, providers, and `extensions.required`, so a project that should be refused runs. A wrong-typed kits entry (`"module": 42`) drops that kit and every kit after it. Unknown keys (`maxFPS`) and clamped values (`maxFps: -5` → uncapped, `shadowResolution` out of range) each get a warning.
- [ ] **Saving project.json.** `ProjectContext::save` never replaces a project.json it could not parse with defaults; today it would destroy a hand-edited file.
- [ ] **Kit failures.** A refused or failed kit makes engine_player's summary say so, and a headless run exits non-zero. Today it prints "N frames headless, no errors" and exits 0, because `KitHost::anyFailed()` is never asked.
- [ ] **Duplicate kits.** Two kits with the same module name are refused by name; eng_module.h says names are unique.
- [ ] **Blame.** An exception thrown from a kit's C system is logged against that kit, not as "eng.world (first edge) threw".
- [ ] **engine_cook exit codes.** engine_cook exits non-zero when anything failed. Today all of these exit 0: "Scene cook failed", "Failed to open registry" (a read-only project), a deleted source scene, and a mesh reference to a file that does not exist.
- [ ] **Trusting the cache.** The cook does not call a damaged cooked file up to date. Its check compares the output's size or hash, so a truncated mesh, scene or .ctex in .cache is recooked, and a deleted .ctex is regenerated.
- [ ] **glTF dependencies.** A glTF's external files (.bin, textures) are part of its dirty check and its DDC key. Today editing DuckCM.png in place leaves the cooked texture stale, and a fresh .cache restores the old texture from the DDC.
- [ ] **Integrity.** Cooked payloads carry a checksum, checked on load: ENCS scenes, HSEM meshes, .ctex, .cshader. Flipped bits are refused today only when they hit a header field. A flipped .cshader still reaches the Metal compiler and aborts in bgfx ("Failed to create Vertex shader") on every build.
- [ ] **Scaffolding.** No tool turns a directory without project.json into a project unless asked (`engine_project create`):
  - engine_cook with no arguments, or `""`, scaffolds the current directory, or cooks the engine repo when run from a build tree. ProjectContext::autoDetect does not search up from the current directory as its usage text says.
  - scene_resave, profiler_frames and engine_host create a missing project directory, the whole path included, and run in it.
  - engine_cook's own comment says this must not happen.
- [ ] **Output-file failures.** These exit non-zero instead of 0:
  - engine_host when `--frame-csv` or `--record-input` cannot be written;
  - engine_cook_worker when its result file cannot be written (today exit 65 with nothing on stderr);
  - import_digest when its input is unreadable, or the front end is unknown (it silently uses assimp).
- [ ] **CLI contract coverage.** import_digest keeps the CLI contract (`--help` exit 0 on stdout; an unknown option is exit 2) and is in cli_contract_test's list.
- [ ] **Smaller CLI items.**
  - engine_cook_worker's memory cap is parsed strictly; `atol` reads `abc` as no cap.
  - `engine_module_probe --addon-manifest --bogus` is refused.
  - A refused module's temporary copy is deleted.
- [ ] **Log lines.** Log lines are not cut at 192 characters where the reason comes last. `dlopen`'s "incompatible architecture" and the kit refusal reasons are lost after a long path (core/logger.h kMsgMax).
- [ ] **scene_resave data loss.** scene_resave warns about every entity or field it drops: an entity with no components, a dangling parentId, `"entities": "x"`, strings in a transform.
- [ ] **Smaller config items.**
  - `assetRoot` naming a directory that does not exist is a warning.
  - input.json `"type": "quantum"` is a warning, not digital.
  - The extensions error's "available:" list has no "(anonymous namespace)" entry.
  - engine_player's usage gives the exit codes it actually returns (provider and extension refusals exit 1; the usage says 3).

## Contract
Each refusal names the file, the key or the argument, and what was wanted. The exit codes stay as cli_args.h and addon_protocol.h define them.

## Log
- 2026-12-03: opened from the adversarial pass. The crash-class findings were fixed the same day: BUG-0116 (C API misuse), BUG-0117 (exit() with the engine alive), BUG-0118 (tools, data files, textures, frame caps).
