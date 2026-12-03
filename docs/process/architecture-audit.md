---
status: as-built
verified: 2026-12-03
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
| `LAYER-02` | nothing outside `src/editor` includes the editor or ImGui | `engineering-standards.md` §7 |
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
| `DET-01` | the fixed step reads no clock and no RNG | `src/runtime/docs/info.md` |
| `HDR-01` | the C ABI headers pull in nothing of ours | `extension-model.md` |
| `RHI-01` | bgfx's math library (`bx/`) spreads no further outside the renderer | `docs/rhi/evidence-coupling.md` |
| `IMP-01` | Assimp is included only by the Assimp front end (`src/assets/import/frontend_assimp*`); no debt since WO-018 deleted the two runtime importers | `docs/plans/imported-scene.md` §2 |
| `CAM-01` | no `bx::mtxLookAt` / `mtxProj` / `mtxOrtho` outside `src/render/view_math.h`: one handedness for every camera | `src/render/view_math.h` |
| `OS-01` | in `src/core` and `src/runtime`, an `#else` after an OS check is `#error "port: …"` or marked `// any OS: <why>`; `docs/process/porting.md` is current | `src/core/os_family.h` |
| `THREAD-01` | `std::thread(`, `std::jthread` and `std::async(` appear nowhere in `src/` but `src/core/thread_start.h`: the engine starts threads through `engine::threads::start` | `src/core/thread_start.h`, `src/core/memory/mem.h` |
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

## 4. What it found, and what that means

Current state (2026-10-01): **67 findings, all baselined, 0 new.** 46 are the
module→module edges recorded as the declared dependency graph. The rest, and
what the rules have caught and closed:

*(2026-11-28: 72 baselined, 0 new. Among the newest are three edges added by
design: the C world API, `src/capi`, reaching `components`, `core` and `scene`
(WO-073), because a C component is a real scene component. Then 85: KIT-01's
12 kit-facing files that reach flecs (WO-073), and `src/editor` reaching
`src/capi` by design (WO-094), because the editor runs a project's C kits at
Play through the C API.)*

*(2026-11-29: 87 baselined, 0 new. Two edges by design for physics behind
its C table (WO-074, DR-0038): `src/physics -> src/core`, the engine's half of
the provider's host services over `mem`, `jobs` and the log; and `src/plugins
-> src/physics`, the engine's physics plugin using the provider's files. Moving
Jolt's job adapter from `src/plugins/` to `src/physics/` removed the cycle
between the two that LAYER-06 had refused.)*

- **The module graph was one cycle (found 2026-09-30, by hand, not by a
  rule).** Eight of 13 modules, `core` among them, were strongly connected:
  LAYER-03 stops NEW edges and never checked that the recorded ones form a
  hierarchy. Five back-edges held it; WO-046 removed four of them (header
  moves: `runtime/jobs` to `core/jobs`, the query cache to `components/`,
  `localMatrixLerp` beside the other lerp helpers, the LOD limit to core),
  and a fifth, `audio -> runtime`, went with the jobs move. WO-047 removed
  the last, `scene -> runtime`: the serializers describe what they need
  through `scene/scene_assets.h` hooks, and the runtime supplies them
  (`runtime/services/scene_assets_host.h`). LAYER-06 now fails on any cycle.

  **The layer order** (each module includes only modules on lower rows):

  | layer | modules |
  |---|---|
  | 0 | `core`, `project` |
  | 1 | `animation`, `audio`, `components` |
  | 2 | `render`, `systems` |
  | 3 | `assets` |
  | 4 | `scene` |
  | 5 | `runtime` |
  | 6 | `plugins` |
  | 7 | `editor`, `tools` |

  This is the longest-path layering of the edges as they stand, not a
  design decree. A new edge that closes no loop passes LAYER-06, and
  LAYER-03 still asks for a decision on it.

- **`RHI-01` ×21** — files outside the renderer using bx's math types. Recorded
  as evidence for the RHI programme (`docs/rhi/evidence-coupling.md`), not a
  defect: shrinking it is part of replacing the backend (WO-026/027, parked).
- **`IMP-01` — found 5, now FIXED.** WO-015 took Assimp out of
  `src/animation/` (three entries) by moving the Assimp helpers into the front
  end. WO-018 removed the last two, the runtime's source parsers
  (`assets/importers/assimp_importer.cpp`, `runtime/services/async_loader/parse.cpp`):
  the runtime reads cooked content only, and RHI-01 lost one with them.
- **`DET-01` ×1** — `hid::nowNs()` inside the fixed step, which the runtime's own
  doc lists as an open hazard ("inert while no tier reads input"). Owned by
  WO-043.
- **`ABI-03` — found 2, now FIXED (WO-044).** `physics2` and `intent` were
  absent from `api_abi_compat_test`'s `frozen[]` list. The header's
  `static_assert`s always pinned them (swapping the two fails the build), so
  this was a gap in the runtime test's list, not an unprotected ABI; closing it
  keeps the rule exception-free, so the next appended group must be listed.
- **`LAYER-01` — found 2, now FIXED.** `src/core/entity_id_util.h` and
  `src/core/transform_utils.h` both included `<flecs.h>` while `src/core/info.md`
  says core may include no ECS header. The code moved rather than the rule being
  softened: `entity_id_util.h` went to `components/` whole, and
  `transform_utils.h` was split — the matrix math stayed in core, the
  `flecs::entity` walkers became `components/transform_hierarchy.h`. The
  destination was chosen *by* `LAYER-03`: every caller already depends on
  `components/`, so it adds no module edge, where `scene/` would have added two.
Everything else is clean, including two things worth stating because they are
easy to assume otherwise: the editor really is a leaf, and every component
re-exported to kits really is in the layout hash.

## 5. What this tool cannot do

Stated plainly, because a green light that is trusted too far is the failure
mode of every checker:

- **It reads text.** No C++ parse, no macro expansion, no `#ifdef` evaluation. It
  is a lint, not a compiler.
- **It only sees tracked files.** A brand-new file is invisible until `git add`.
  That is deliberate (`Kits/` and `fps_shooter/` are gitignored and not ours to
  gate) but it means the check on a work-in-progress file comes one step late.
- **It cannot judge design.** Whether a boundary *should* exist, whether an
  abstraction earns its weight, whether a 900-line file is too big, whether a
  dependency is reasonable — all human calls. `LAYER-03` does not say an edge is
  wrong; it says an edge is *new*, and asks for a decision.
- **It is not a substitute for the build.** Real layering violations that only a
  linker sees (a symbol pulled through a static library) are invisible here. The
  shipping-runtime CI leg, which asserts Assimp is not linked into the player, is
  the check for that class.

## 6. Running it periodically on the home server

The audit needs no build and no GPU, which makes it the cheapest lane the farm
has and the only one worth running on **every** commit rather than nightly.

`scripts/audit_cron.sh` is the entry point: it fetches into its own checkout,
runs the audit with `--check --with-external`, writes a report plus JSON, appends
to the SQLite results DB, and alerts only when the exit code says something
**new** appeared. Install it as a systemd timer (the header of the script has the
unit files) or a cron line.

It obeys the rule the farm plan already sets for itself
(`automated-testing-soak-fuzz-plan.md` §7.4): **the server never pushes.** It
writes a report and rows; a human decides what to do.

### The database

Two tables, added to the farm schema from that plan's Part 5 and following its
§5.3 dedup-at-the-source shape:

```sql
CREATE TABLE audit_run (
    id INTEGER PRIMARY KEY, run_id INTEGER,   -- farm run(id) when soakd drives it
    commit_sha TEXT NOT NULL, at_utc TEXT NOT NULL,
    new_count INTEGER NOT NULL, debt_count INTEGER NOT NULL);

CREATE TABLE audit_finding (
    signature TEXT PRIMARY KEY,               -- rule|subject, stable across edits
    rule TEXT, subject TEXT, detail TEXT, severity TEXT,
    first_seen TEXT, last_seen TEXT, first_commit TEXT, last_commit TEXT,
    hit_count INTEGER DEFAULT 1, baselined INTEGER NOT NULL);
```

Because a finding is keyed by signature with `first_commit`/`last_commit`, the
questions that matter are one query each: what appeared this week, what has been
debt for six months, which rule produces the most churn, and — the one a report
file cannot answer — *when* a violation first entered the tree.

```sql
-- new since a date
SELECT rule, subject, first_commit FROM audit_finding
WHERE baselined = 0 AND first_seen > '2026-09-01';

-- debt, oldest first: the cleanup queue
SELECT rule, subject, first_seen FROM audit_finding
WHERE baselined = 1 ORDER BY first_seen;
```

### Suggested cadence

| lane | cost | when |
|---|---|---|
| `engine_audit --check --with-external` | seconds, no build | every commit / hourly |
| `ctest -L unit` in the Linux container | minutes | every commit |
| `-L fuzz-regress`, `-L stress` | minutes | nightly |
| `-L soak`, fuzz explore | hours–days | the farm's long lanes |

The audit's place in that list is the point: it is the only one that answers
"has the architecture drifted?" and it costs nothing, so there is no reason for
it to be the lane that runs least often.

## 7. Adding a rule

1. Write a `rule_*()` returning a `Rule` with an id, a title, the **document that
   already states the claim**, and a `why` that names what breaks.
2. Add it to `RULES`.
3. Run `--update-baseline` if it finds existing violations, and say in the commit
   why they are accepted rather than fixed.

A rule whose `source` is empty is a rule someone invented while writing a
checker. Write the claim into the subsystem's `info.md` first, where it can be
argued with.
