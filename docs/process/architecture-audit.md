---
status: as-built
verified: 2026-12-16
covers:
  - scripts/engine_audit.py
  - scripts/audit_cron.sh
  - scripts/audit_baseline.json
tests:
  - tests/CMakeLists.txt
---
# The architectural audit

`engine_doctor.py` checks the **document** contract — does a doc exist, is it
stale, does its tier claim have evidence. It says nothing about the **shape** of
the code. This tool checks the shape.

> **The rule behind it is the same one `engineering-standards.md` opens with:** a
> claim nobody can check is a claim that will quietly stop being true. The shape
> rules were all prose, in thirteen different `info.md` files, and prose decays
> in one specific way — not by being repealed, but by one `#include` added to fix
> one compile error in a file nobody thought of as belonging to that layer.
> That is exactly how the GPU seam drifted in four places before
> `check_gpu_seam.py` existed. This generalises that script to the other
> boundaries the engine claims to have.

## 1. Running it

```bash
python3 scripts/engine_audit.py                  # human report
python3 scripts/engine_audit.py --check          # gate: fails on NEW findings
python3 scripts/engine_audit.py --with-external  # + doctor, gpu seam, std includes
python3 scripts/engine_audit.py --list-debt      # only the accepted findings
python3 scripts/engine_audit.py --json r.json --sqlite farm.db --run-id 7
```

It is also a ctest lane: `ctest -L audit` (and it runs inside `-L unit`, so CI
gates on it like the other seam checks). No build, no GPU, ~2 seconds.

## 2. The rules

Each one is a claim some document already makes. The `source` column is where
the claim lives, because a check whose rationale is only inside the checker is a
rule nobody agreed to.

| id | rule | stated in |
|---|---|---|
| `LAYER-01` | `src/core` includes no renderer, ECS or editor header | `src/core/info.md` |
| `LAYER-02` | nothing outside `src/editor` includes the editor | `engineering-standards.md` §7 |
| `UI-01` | what a game links (`src/` but the editor and tools, `include/`, `modules/`, `samples/` but a sample's own tools) calls no libgui docking (`libgui_dock_*`, `LibguiDock*`), and outside `src/` includes no editor file | `docs/contracts/game-ui.md`, WO-067 |
| `UI-02` | the libgui editor's files (`src/editor/libgui/`, and every `src/editor` file they include) name no bgfx and no `gpu::` handle, nor include them; not baselinable | `docs/contracts/renderer-provider.md`, WO-099 |
| `UI-03` | no ImGui anywhere: no `imgui`/`ImGuizmo` include, `ImGui::` or `IMGUI_` under `src/`, `include/`, `modules/`, `samples/` or `tests/` | DR-0045, WO-106 |
| `PLAT-01` | one window backend: no file under `src/`, `include/`, `modules/`, `samples/` or `cmake/` names GLFW, in code or comment; not baselinable | WO-103 |
| `API-01` | nothing new includes the deprecated `<engine/engine.h>` (it includes the engine's private headers); today's four users are debt until WO-156 | DR-0046, WO-156 |
| `LAYER-03` | no new module→module edge without a decision | `docs/plans/subsystem-audit.md` §2 |
| `LAYER-04` | `src/render/world` is GPU-free *and* runtime-free | `src/render/world/info.md` |
| `LAYER-06` | the module graph has no cycle; **not baselinable** — every cycle fails, naming its modules and the files behind each edge | §4 below (the layer order) |
| `LAYER-05` | `src/assets/import/` (except `frontend_*`) includes only the standard library and itself | `src/assets/import/imported_scene.h` |
| `ABI-01` | every API group has a frozen size, a pinned offset, a client guard row and a host row | `extension-model.md` §1.3 |
| `ABI-02` | group offsets tile with no gap and no overlap | `engine_api_table.h` |
| `ABI-03` | `api_abi_compat_test`'s frozen list covers every group | `tests/api_abi_compat_test.cpp` §1 |
| `ABI-04` | every kit-visible component is in `componentLayoutHash` | `tests/component_abi_test.cpp` |
| `TEST-01` | every fuzz target has a corpus with seeds, and vice versa | soak-fuzz plan §1.4 |
| `TEST-02` | every test file is registered with ctest | `engineering-standards.md` §4.1 |
| `DET-01` | simulation code and our Lua read no clock and no RNG, but for the files it lists with a reason | `src/runtime/docs/info.md` |
| `DET-02` | simulation code uses no unstable sort and walks no unordered container, but where a `// total:` or `// order-free:` comment says why the order is safe | `docs/work/WO-143-determinism-guarantee.md` |
| `HDR-01` | the C ABI headers pull in nothing of ours | `extension-model.md` |
| `RHI-01` | bgfx's math library (`bx/`) spreads no further outside the renderer | `docs/rhi/evidence-coupling.md` |
| `IMP-01` | Assimp is included only by the Assimp front end (`src/assets/import/frontend_assimp*`); no debt since WO-018 deleted the two runtime importers | `docs/plans/imported-scene.md` §2 |
| `CAM-01` | no `bx::mtxLookAt` / `mtxProj` / `mtxOrtho` outside `src/render/view_math.h`: one handedness for every camera | `src/render/view_math.h` |
| `OS-01` | in `src/core` and `src/runtime`, an `#else` after an OS check is `#error "port: …"` or marked `// any OS: <why>`; `docs/process/porting.md` is current | `src/core/os_family.h` |
| `OS-02` | in `src/` and `include/`, an OS header (`<windows.h>`, `<pthread.h>`, `<sys/mman.h>`, `<dlfcn.h>`, …) is included only by `src/core/os/`, the platform backends (`src/runtime/platform/`) and three named files (the last the wgpu renderer's `CAMetalLayer`, WO-146): the engine calls the OS through `engine::os` | `src/core/os/os_system.h`, WO-021 |
| `THREAD-01` | `std::thread(`, `std::jthread` and `std::async(` appear nowhere in `src/` but `src/core/thread_start.h`: the engine starts threads through `engine::threads::start`, which gives each 8 MB of stack on every OS (`os::startThread`) | `src/core/thread_start.h`, `src/core/memory/mem.h` |
| `DOC-01` | every directory of code is covered by some document | `engineering-standards.md` §1 |
| `PROV-01` | a provider's files (its manifest's `"files"`) include no other provider's files, except a header its kind shares as the contract (`"shares"`) | `docs/plans/provider-selection.md` §6, WO-087 |
| `PROV-02` | a provider's files include none of the runtime's internals (`runtime/runtime.h`), the editor or the tools: it is given what it needs in a `ProviderContext` | `src/runtime/provider_registry.h`, WO-087 |
| `HDR-02` | every header in `include/eng/` includes only `include/eng/` (normalised, so `../` cannot leave it) and an allowlist of standard headers; **not baselinable** | `docs/plans/engine-api.md` §8, DR-0028, WO-095 |
| `RHI-02` | the RHI library (`modules/rhi/`) includes nothing outside itself (no engine, bgfx, bx or `eng/` header; its CMake names no engine target, no `CMAKE_SOURCE_DIR`, no `../`), and nothing outside it includes the RHI except as `<rhi/...>` or reaches into `modules/rhi/src` or `/include` from CMake; **not baselinable** | DR-0012, WO-057 |
| `KIT-01` | what kits and providers include reaches no flecs, followed through our own headers: `include/engine/`, `include/eng/`, `src/plugins/` and the C kit (`samples/combat_c/`). The 12 found on 2026-11-28 are the baseline, which only shrinks as headers move onto the C API | `docs/plans/engine-api.md` §9 step 3, DR-0028, WO-073 |

`bx` is **not** treated as a graphics dependency, matching `check_gpu_seam.py`'s
exclusion — it is the math library, and conflating the two would make
`core/transform.h` a violation for using `bx::Vec3`.

## 3. The baseline, and why the gate is a ratchet

`scripts/audit_baseline.json` records the findings that existed when each rule
was written. `--check` fails only on findings **not** in it.

This is not leniency, it is the only way adoption works. A new checker that
reports 40 pre-existing violations on day one becomes a red light everyone
learns to walk past, and then it is worse than nothing. The debt stays visible —
every report prints it, `--list-debt` prints nothing else — while new violations
are blocked.

Signatures are `rule|subject` with **no line numbers**, so moving a violation
around a file does not read as "fixed one, found another".

Shrinking the baseline is the cleanup. Adding to it requires `--update-baseline`
and a reason in the commit message; nothing else should ever write that file.

One rule is outside the ratchet. `LAYER-06` (no module cycle) is
`baselinable=False`: `--update-baseline` does not record its findings, and a
LAYER-06 entry edited into the file by hand is ignored. A cycle is not a debt
to pay down later, because once one exists there is no layer order left to
reason from.

## 7. Adding a rule

1. Write a `rule_*()` returning a `Rule` with an id, a title, the **document that
   already states the claim**, and a `why` that names what breaks.
2. Add it to `RULES`.
3. Run `--update-baseline` if it finds existing violations, and say in the commit
   why they are accepted rather than fixed.

A rule whose `source` is empty is a rule someone invented while writing a
checker. Write the claim into the subsystem's `info.md` first, where it can be
argued with.
