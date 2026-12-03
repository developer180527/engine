---
status: reference
---
# Open — known, unpinned, and deliberately visible

**Things that are wrong, or are a deliberate cost, and have no regression test.**

The other half of `bug-ledger.md`'s honesty: the ledger says what is fixed and
proven, this says what is known and not.

## What does NOT belong here, and why the list is short

This file was 598 lines and 46 items on 2026-08-29, and a classification found
that **the title was true of seven of them.** The rest were doing three other
jobs:

| what it was | count | where it went |
|---|---|---|
| Windows / cross-ISA port findings, all FIXED | 25 | [`port-log-windows.md`](port-log-windows.md) |
| fixed defects **duplicating** a `BUG-NNNN` entry | 8 | deleted; the ledger is the single source of truth |
| fixed defects with **no ledger entry at all** | 4 | BUG-0040 … BUG-0043 |
| stale — the thing it described was no longer true | 1 | deleted |
| a note about an existing entry | 1 | folded into BUG-0009 |

So three rules, and they are what keep this file from becoming what it was:

1. **Fixed goes to the ledger, not here.** If it has a mechanism and a fix it is a
   `BUG-NNNN` with a `pinned-by`. Four defects sat only in this file, findable by
   nobody, because that rule was not written down.
2. **Nothing is duplicated from the ledger.** Eight items described a defect that
   already had a numbered entry and a test. When two records of one defect drift,
   nothing says which is true.
3. **An item that turns out to be FIXED is a finding**, exactly like a stale doc —
   and unlike a doc, nothing here is machine-checked, so it is found by reading.
   `CI has never run the unit lane` survived here long after `ci.yml` grew
   `ctest -L unit`.

## The schema

Free prose, with three optional trailers a human should be able to answer:

* **since** — when it was first recorded, so age is visible.
* **where** — the file or subsystem it concerns. `engine_doctor` checks this path
  exists, the same check the ledger's `where:` gets.
* **trigger** — what would make this worth doing. An item with no trigger is a
  complaint; an item with one is scheduled work that has not come up yet.

---

- **A portability regression can now sit on main for up to a day.** The gating
  macOS leg runs on every push; the four Linux/Windows legs run nightly and on
  `workflow_dispatch`. Deliberate — wall clock was 11m27s set entirely by
  Windows, for a verdict macOS had already given, and the test lane inside it is
  20 seconds. All five legs are `experimental: false`, so the nightly is a hard
  failure rather than an amber note, and the full matrix is one dispatch away
  before anything that matters. Revisit if a regression ever survives a night.

- **The push path is now bounded by TSan (~6m50s), not macOS (~4m53s).** Left
  there on purpose: the sanitizer lanes are the highest-yield minutes in the
  whole workflow — BUG-0001, 0002 and 0003 all came from them — so moving them
  off the push path to save under two minutes would undercut the reason most of
  this ledger exists. If pushes need to get faster again, TSan is the next
  candidate and the cost is stated here rather than discovered.

- **The build is ~110 link steps with a 97% compiler-cache hit rate.**
  Compilation is already free; the six minutes are ~85 test executables each
  statically linking the whole engine, and sccache does not cache links. Trimming
  targets cannot move that — the levers are a shared engine library or fewer,
  larger test binaries, both with real tradeoffs.

These are known, unpinned, and deliberately visible rather than tidied away.

- **Cooked formats have an independent reader now — every one of them.**
  `tests/cooked_format/` parses `.cooked`, `.cmat`, `.ctex`, `.cshader` and the
  DDC record manifest from outside C++, with no engine code. A C++ save/load
  round-trip proves the writer and reader agree WITH EACH OTHER and nothing
  more; both can move together and stay green.

  What remains open is the second half of the same idea: the readers pin
  STRUCTURE, not content equality across platforms. Diffing two machines' cooked
  bytes over the same corpus is the DDC's load-bearing assumption (assetlib
  issues.md O2) and the cross-ISA determinism lane in the soak plan — and this
  crate is now the tool that could do it without either engine running.

- **Windows kits are blocked on design, not a flag.** `hot_reload_game` is a
  MODULE that deliberately links nothing and resolves engine symbols from the
  host executable at load — a Unix idiom. A Windows DLL must resolve every symbol
  at link time, so it fails LNK2019 on flecs' globals. Making it work means
  `engine_host` EXPORTING the symbols a module may use (Windows exports nothing
  from an EXE by default, and WINDOWS_EXPORT_ALL_SYMBOLS covers DLLs only) and
  the module linking the generated import library. Both Windows legs otherwise
  report ZERO compile failures and build all 76 tests.

- **The ledger is not updated by the gate that checks it.** `engine_doctor`
  validates entries that EXIST — ids unique, class known, `pinned-by` present —
  and structurally cannot notice an entry that should exist and does not. Three
  commits fixing seven defects landed before this was spotted, and only because
  someone went looking. Nothing automated will catch the next one; the discipline
  is "a fix and its entry land together", and that is a human rule.

- **The backfill is incomplete.** Twelve `issues.md` files hold roughly 2,400
  lines of documented, already-fixed defects. The entries above are today's
  findings plus the recent ABI and audio work. Older subsystems — the renderer's
  R10–R21, the asset cookers, assetlib — are not yet indexed, and until they are
  the histogram under-reports.

- **The window backend allocates outside the engine, and both backends do.**
  GLFW is vendored at 3.5, which has `glfwInitAllocator`; SDL3 has
  `SDL_SetMemoryFunctions`. Neither is wired, so whichever backend a build
  selects allocates through libc — invisible to the tagged heaps and the census.

  Deferred as ONE item rather than half-done. Fixing GLFW alone leaves the
  identical hole for the backend that is meant to replace it, and
  `ENGINE_WINDOW_BACKEND` still defaults to `glfw` ("default, complete") with
  sdl3 marked "in progress", so neither is safe to treat as the legacy one yet.

  **2026-12-02, SDL3's half is done (WO-102):** `Sdl3Platform` routes SDL's
  allocations into `mem::Tag::Platform` through `SDL_SetMemoryFunctions`
  (`tests/sdl3_platform_memory_test.cpp`). GLFW's half is left to die with it
  (WO-103) rather than be wired for a backend on its way out. SDL3 has been
  the default since 2026-12-03, so a default build's window backend now
  allocates through the engine; only a build that selects `glfw` does not.

  The volume is low and bounded — both allocate at init and window creation, not
  per frame — which is the honest reason this is deferred rather than urgent. It
  is recorded because "everything the runtime allocates goes through
  `engine_core`" is either true or it is not, and today it is not.

  - **since** 2026-08-29
  - **where** src/runtime/platform/
  - **trigger** SDL3 becoming the default backend, or the first memory census
    that has to account for every byte

- **Nine of the ten routed libraries have no test.** `src/core/memory/info.md`
  lists which hook each vendored library is wired through — Jolt, bgfx/bx, Lua,
  flecs, ozz, enkiTS, miniaudio, ImGui, Recast/Detour — and only the last has a
  test asserting its allocations actually land on the engine heap (`nav_test`,
  added with BUG-0044). The rest are a table in a document.

  A dependency bump that changes a hook's shape, or a new library nobody wires,
  passes CI in silence — which is exactly how BUG-0044 survived: nine libraries
  were routed and the tenth was not, and nothing could tell.

  - **since** 2026-08-29
  - **where** src/core/memory/info.md
  - **trigger** any vendored dependency bump; cheap for the libraries with a
    trivial construct-one-object path (Lua, flecs, ozz)

## Transform authority, left open by stage 3b (2026-09-09)

- **Scale does not reach a collider.** `spawnBody` sizes shapes from
  `RigidBody`'s half-extents, not from `Transform.scale`, so scaling an entity
  at runtime changes what is drawn and not what is collided with. Scale is
  therefore gameplay-owned and the authority watcher deliberately never reports
  it — which is correct for the watcher and leaves the underlying mismatch
  unresolved. Re-creating the shape on a scale change is the obvious fix and is
  a cost nobody has measured.
- **Attachment without constraints.** Physics bodies are now refused inside
  hierarchies, which removes a silent desync class and removes the only way to
  attach a body to something — a turret on a tank, a held object. Physics
  constraints are the real answer and do not exist. Until they do this is a loud
  limitation rather than a quiet corruption, which is the trade that was chosen.
- **Authority is derived at runtime; Unreal declares it at author time.** UE's
  `Mobility` (Static / Stationary / Movable) is a property authored on the
  component rather than derived from it. (This entry used to add that it is
  "validated when the actor is placed"; Unreal does not document that, and it was
  removed.) Here it is derived from `RigidBody::bodyType` and enforced by a debug
  watcher, so
  the first time a designer learns their write is dropped is when the watcher
  fires. Surfacing the derived authority in the inspector and validating on
  scene load is cheap and not done.
- **Backend-shaped authority.** The table keys off `RigidBody::bodyType` and
  `CharacterController`, both Jolt-shaped. A second physics backend, or a
  non-physics mover, needs this generalised.
- **The C ABI carries teleport and not the rest.** `EngineApiPhysics2V1` has
  `teleport` only. A native kit still cannot submit a `MoveContribution`, set a
  kinematic target, or switch a body type — those have no C entry point, and
  `SetBodyType` has no implementation at all. (Intents DO now reach the C ABI —
  `EngineApiIntentV1`, 2026-09-13 — so a kit can read what the player asked for
  replayably; it still cannot submit the contribution it derives from it.)
