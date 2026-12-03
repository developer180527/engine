---
status: as-built
tier: hardened
verified: 2026-12-03
covers:
  - src/core/
tests:
  - tests/profiler_test.cpp
  - tests/arena_test.cpp
  - tests/stress_deep_tree.cpp
  - tests/stress_swarm.cpp
---
# Core

## Purpose
Dependency-light fundamentals used by every other subsystem. Nothing here may
include renderer, ECS, or editor headers.

**Checked, not merely stated** (2026-09-16): `scripts/engine_audit.py`'s
`LAYER-01` rule fails the build on a renderer, ECS or editor include in this
directory. It was written against a tree where this paragraph was already false
— `entity_id_util.h` and `transform_utils.h` both included `<flecs.h>` — and
both moved out rather than the rule being softened. `<bx/math.h>` is not counted:
it is the math library, the same exclusion `check_gpu_seam.py` makes.

## Contents
- **`handle.h`** — `Handle<Tag>`: type-safe uint32_t wrapper for registry
  slots. Slot 0 is reserved as the null handle in every registry.
- **`worldToLocalMatrix` / `worldToLocalPose`** (`transform_utils.h`,
  2026-09-09) — the ONE place a world pose is brought back under a parent.
  Four sites hand-rolled it — `jolt_plugin.h` for bodies and for characters,
  `gizmo.h`, `hierarchy_panel.h` — and **all four ignored `safeInvert`'s
  return value**. On a singular parent every one of them used IDENTITY as the
  inverse, which does not mean "no parent": it means the child's LOCAL
  transform is overwritten with its WORLD one, so the entity jumps by the
  parent's full pose, once, with no diagnostic. A child under a parent 100
  units away moves 100 units.

  It **clamps rather than declines.** Declining — leave the pose alone and
  freeze the entity — leaves it stuck with no repair path even after it is
  reparented under a healthy ancestor, because the freeze has no way to notice
  the parent got better. Clamping the degenerate axes to ±1e-4 (sign preserved,
  so a mirrored parent stays mirrored) is what game engines do and is
  recoverable the frame the parent stops being singular. A zero scale is not
  exotic: it is how content hides things, and how a shrink animation passes
  through zero on the way somewhere else. `g_singularParentClamps` counts;
  warned once, because a parent singular this frame is singular every frame.
- **`transform.h` / `transform_utils.h`** — position/rotation(quat)/scale
  component + matrix composition helpers (bx conventions, row-major).
  `Transform::getMatrix` writes the SRT matrix directly rather than composing
  it with two `bx::mtxMul`s: same 16 floats, but the multiply form spent 128
  multiplies computing them, three quarters against the structural zeros of a
  diagonal S and a near-identity T. It is the most-called function in the
  engine, and it was the bulk of the renderer's extraction cost at 20 000
  objects. Bit-exact equivalence to the two-multiply reference is asserted over
  randomised transforms in `tests/extract_partition_test.cpp` — including
  negative, non-uniform and zero scale.
  `getMatrix`'s standing contract is unchanged and load-bearing: `m[12..14]`
  equals `position` exactly, whatever the scale or rotation, which is how the
  gizmo reads position back out.
  The walkers — `getWorldMatrixLerp`, `getWorldMatrixLerpFrom`,
  `getWorldMatrix`, `safeReparent`, `isAncestorOf`, `hierarchyDepth` — moved to
  `components/transform_hierarchy.h` on 2026-09-16: they take a `flecs::entity`,
  and this layer may not include the ECS. `localMatrixLerp` followed them on
  2026-10-01 (WO-046): it takes a `PrevTransform`, and core including that
  component header made core part of the module cycle. The matrix math they all
  call (`nlerpQuat`, `quatFromMatrix`, `safeInvert`, ...) stayed here.
  Passing components in rather than looking them up is worth several ms per
  frame at scene scale — see `src/render/issues.md` R14.
- **`bone_limit.h`** — two limits (WO-053): `kMaxSkeletonBones` (1 024, ozz's
  joint ceiling), the most bones a skeleton may have, stated once for the
  palette pool, `SkinnedMesh`, the animator and the cook back end, which
  refuses a larger rig by name; and `kMaxDrawBones` (128), the most one draw
  uploads, which is the shaders' bone uniform (`render_pipeline_test` checks
  their literal against it) and the size of a cooked bone map. Here, not in `animation/`, because `SkinnedMesh` is a
  component and components depend on core only (WO-040).
- **`jobs/`** — (2026-11-26: a torture test found and fixed three defects, BUG-0073 to
  BUG-0075; `jobs/info.md` has the results.) The job system (`jobs.h`; since 2026-11-14 the engine's own
  scheduler behind it, compiled into `engine_core`, DR-0036; enkiTS, kept as a
  second backend for comparison, was removed the same day, WO-079); see
  `jobs/info.md`. Moved from `src/runtime/jobs` on 2026-10-01 (WO-046): it
  depends on core alone, and the renderer, systems and audio including it
  from `runtime/` made them depend on the orchestration layer. It is still
  compiled into `engine_core`.
- **`lod_limit.h`** — `kMaxLodLevels` (4), for the `LodMesh` component and the
  render world's selection alike. Moved from `render/world/lod.h` (WO-046), so
  components need not include render.
- **`thread_stack.{h,cpp}`** — run work on a thread whose stack size we
  chose (`engine::threads::runWithStack`). For code whose recursion depth an
  input file decides: Assimp's readers recurse per node level, and a caller
  on a 512 KB macOS secondary thread crashed on a file an 8 MB main thread
  read. The size is a reservation, committed only as touched. Returns false
  rather than running on the caller's stack when no thread can be made
  (WO-039).
- **`thread_qos.{h,cpp}`** — tell the OS scheduler what a thread is FOR.
  Three classes (`Interactive` / `Initiated` / `Utility`) plus a read-only
  `Unclassified`, applied to the CALLING thread — every platform primitive
  underneath is self-scoped, so there is deliberately no `setFor(handle)`.
  Exists because **`pthread_create` does not inherit the creator's class**: it
  produces `QOS_CLASS_DEFAULT` (21), one step *below* the main thread's
  `USER_INTERACTIVE` (33), so an unclassified pool runs demoted by omission.
  Measured at a 14.5x per-thread advantage under contention, and invisible on an
  idle developer machine — see `docs/plans/resource-policy.md` §3.1.
  `Unclassified` is a read-only sentinel and `setForCurrentThread` refuses it;
  it exists so a test can tell "we set this" apart from "nobody did", a
  distinction the first version of `thread_qos_test` silently could not make.
  Callers today: the enkiTS pool (`Initiated`) and `CookService::cookLoop`
  (`Utility`). Pinned by `tests/thread_qos_test.cpp`.
- **`math_types.h`** — small shared math types.
- **`display_transform.h`** (2026-09-17, colour pipeline stage B) — exposure
  (`ev100`, `exposureFromEv100` — Filament's `Exposure.cpp` — and manual
  `exposureGain`) and Khronos PBR Neutral with a derived inverse. The CPU reference
  `shaders/colour.sh` is held to by `colour_test`. AgX is deliberately absent: its
  published references disagree (colour-pipeline.md §4a).
- **`display_output.h`** (2026-09-18, colour pipeline stage C) — what the screen
  at the other end can show: `OutputEncoding` (sRGB-encoded [0,1], or extended
  linear where 1.0 is SDR white and more is headroom), the headroom itself, and
  `unitScale` for surfaces like scRGB whose 1.0 is 80 nits rather than SDR white.
  Vocabulary only; the platform layer fills it in.
- **`cube_lut.h`** (2026-09-17) — the `.cube` grading LUT parser and a trilinear
  CPU reference. Untrusted input by construction: it refuses unknown keywords, 1D
  LUTs, sizes outside 2..128, counts that are not exactly size³, non-finite values
  and empty domains, and is fuzzed (`fuzz_cube_lut`). Red changes fastest; pinned
  with channel-distinguishable values, because a swapped reader still returns an
  identity on grey.
  A NaN channel reads as 0 (2026-10-03): `std::clamp` passes NaN through and
  `(int)NaN` is INT_MIN on x86-64 but 0 on arm64, so it indexed outside the
  table on x64 only (`fuzz_cube_lut` segfaulted on the Linux x64 legs, WO-038).
- **`colour.h`** (2026-09-17, colour pipeline stage A) — the sRGB transfer
  function, `srgbToLinear` / `linearToSrgb`, IEC 61966-2-1 piecewise (not a 2.2
  power). The ONE CPU definition: the renderer's clear colours and Kelvin lights
  and the texture cooker's mip filter all use it, and `shaders/colour.sh` is its
  GPU twin. `tests/colour_test.cpp` pins the standard's values (sRGB 0.5 ->
  0.214041), continuity at both cutoffs, every 8-bit round trip, and reads
  `colour.sh` to require exactly the same constants — a 2.2 typo in the shader, or
  in this file, fails the unit lane.
- **`entity_id_util.h`** — **moved to `components/entity_id_util.h`**
  (2026-09-16). Every function in it takes a `flecs::world` or `flecs::entity`,
  so it could not stay in a layer that may not include the ECS. The rule that
  matters travelled with it and is documented in `src/components/info.md`:
  loaders build an `EntityIdIndex` once per load, because the O(n) `findById` is
  for one-off lookups and calling it per entity is what made scene load
  quadratic (runtime `issues.md` H.0b).
- **`logger.h`** — LOG_INFO/WARN/ERROR/SUCCESS → stdout + editor console.
- **`profiler.h`** — extensible instrumenting profiler (hub + channel
  registry; timer is the first channel). `ENGINE_PROFILE_SCOPE("name")`.
  GPU/ECS-free so it times boot and works in engine_core tools. Hardened:
  fixed-capacity buffers (overflow drops+warns), parent IDs, platform clock
  seam, cache-line-aligned recorders. See `docs/guides/performance.md`.
- **`mem_counters.h/.cpp`, `global_new.cpp`** — the process-wide `operator new`/`delete`
  replacement (`global_new.cpp`; the counters and `mem::SystemNewScope`'s depth
  are in `mem_counters.cpp`). Two independent switches: **ENGINE_MEM_ROUTE defaults to 1**, so the default build ROUTES
  every allocation into the tagged heaps (`mem::alloc` with the thread's
  MEM_SCOPE tag) — that is what makes std containers land in tagged heaps with
  no container rewrites. `ENGINE_MEM_ROUTE=0` falls back to count+malloc, which
  is what the heap sanitizers need: the root CMakeLists sets it automatically
  under ASan/LSan so allocations keep SYSTEM provenance. ENGINE_MEM_COUNT adds
  the counters independently; read per-frame deltas via runtime's MemoryChannel.

  **Only an image whose operator delete is the process's may use it.** In a
  program that links the engine statically the engine's `operator delete`
  replaces the system's, so libc++ frees through it too. A shared library
  cannot replace it: libc++ keeps the system's, and any `std` object that one
  side allocates and the other frees crosses allocators. `libeng` hit it twice:
  `std::thread`'s bookkeeping (2026-11-11), then a `std::string` that libc++
  grew out of line, in Release only (BUG-0108). So `libeng` defines its own
  global new and delete on the system allocator (`src/capi/eng_global_new.cpp`;
  counted, not tagged), and `global_new.cpp` is its own archive member so the
  linker never pulls it into an image that defines its own. `eng_global_new_owner`
  reads libeng's link map to keep it that way; `eng_shared_test` runs it.

  `engine::threads::start` (`thread_start.h`) still holds a
  `mem::SystemNewScope` around `std::thread`'s creation, the first fix for the
  same fault. It is no longer load-bearing anywhere. Audit rule THREAD-01 keeps
  `std::thread(` out of the rest of `src/`, which also places every thread's
  scheduling class. Tests: `mem_test`, `eng_global_new_owner`, `eng_shared_test`.

  **The alignment contract is the part to get right.** The plain
  `operator new(size_t)` must return storage aligned to
  `__STDCPP_DEFAULT_NEW_ALIGNMENT__` — NOT `alignof(std::max_align_t)`, which is
  8 on macOS arm64 and MSVC x64 while the required value is 16 on both. Both
  libc++ and MSVC's STL send a type through the ALIGNED overload only when
  `alignof(T) > __STDCPP_DEFAULT_NEW_ALIGNMENT__`, so a 16-byte-aligned type is
  not over-aligned: it takes the plain overload and depends entirely on that
  guarantee. Getting it wrong handed every `std::vector<ozz::math::SoaTransform>`
  back at 8-byte alignment and segfaulted ozz's `_mm_store_ps` on Windows x64
  only — three platforms hid it (BUG-0028). Every aligned overload is routed
  too, including the sized and nothrow forms; a mismatched pair there frees a
  pointer the other allocator never handed out.
- **`frame_arena.h`** — linear bump allocator for per-frame transient data;
  reset() frees everything in O(1). Opt-in/explicit (our code uses it, it
  intercepts nothing). Lifetime: valid only within the frame; trivial
  destruction only; one arena per thread. EngineRuntime owns one (4 MB),
  reset each frameBegin; reach it via `engine.frameArena()`. Since 2026-11-14
  its block and overflow come from the engine heap under a tag (they were
  `malloc`, invisible to the memory telemetry), and `mark()`/`rewind()` make it
  a stack, which is what `jobs::ScratchScope` stands on.
- **`json_read.h`** — bounds- and type-safe reads out of `nlohmann::json`.
  Exists because the SAME bug was written four times: nlohmann's CONST
  `operator[](size_type)` is UNDEFINED BEHAVIOUR out of range (it is not
  `at()` — no check, no exception), and `value(key, default)` THROWS rather
  than falling back when the key exists with the wrong type. The two hide each
  other: the throw gets there first, so the UB only surfaces once the throw is
  fixed. Found in `scene/entity_serializer.h` (five sites), `scene_serializer`'s
  parent pass, `editor/editor_prefs.h` (a live segfault on the project-open
  path) and `editor/undo_stack.h`. Non-finite values are refused too — JSON has
  no NaN literal but `1e999` parses to +inf, and an infinite scale corrupts a
  frame far from the load that caused it. The contract is uniform: a missing,
  wrong-typed, short, or non-finite value leaves the destination ALONE, so
  callers never get a zero they did not ask for.
  The same treatment now covers INTEGERS and STRINGS (`readU64`, `readU32`,
  `readString`): `j.value(key, 0u)` throws on a wrong-typed key exactly as the
  float form did, and an `"id": "3"` in a hand-edited scene must not become an
  exception escaping a cook thread. `readU32` additionally refuses a value that
  does not fit rather than truncating it into a different id.

### `json_read.h`: nesting depth (BUG-0118)
`jsonread::parseBounded(input, maxDepth = 256)` parses as `json::parse` does and
throws the same `parse_error` when the input is nested deeper than `maxDepth`.
nlohmann parses iteratively, but copying a tree recurses, so a scene nested
100,000 deep used to parse and then overflow the stack when the loader copied
it. The scene loader and the scene cooker parse with it.

## Rules
- Keep this layer header-only and free of engine state; it should compile in
  a unit test with no GPU, no ECS, no filesystem.
- **An unknown OS is a compile error, never silently POSIX** (WO-006). OS
  code is `#if defined(_WIN32) … #elif ENGINE_OS_POSIX … #else #error "port: …"`,
  with `ENGINE_OS_POSIX` defined once in `os_family.h`. A `#else` that suits any
  OS says `// any OS: <why>` on the same line. Audit rule OS-01 enforces both,
  and `docs/process/porting.md` is the generated list of every `port:` item.


## The log ring (2026-08-11 rewrite)

`logger.h` is `elog::` — a fixed-slot, lock-free ring. The old `Logger` cost
**2.44 µs per line**, measured with stdout to `/dev/null` so terminal I/O was
excluded, and the decomposition is the whole story:

```
vsnprintf only            0.157 us
+ printf to /dev/null     0.280 us  (+0.123)
+ mutex + vector shift    2.431 us  (+2.151)   <- 88% of the cost
```

It was a `std::vector<LogEntry>` doing `erase(begin())` at 1024: an O(n) shift of
a thousand entries each holding two `std::string`s, plus two heap allocations per
line. A thousand lines in a frame cost 2.4 ms.

After, on the same machine:

| | before | after |
|---|---|---|
| a recorded line | 2.437 µs | **0.163 µs** — essentially just the `vsnprintf` |
| a line whose category is FILTERED | 2.437 µs | **0.0007 µs** |
| console redraw | 24.9 µs for 1 024 records | 11.4 µs for **4 096** |
| 8 threads writing | one mutex, one memmove each | 0.186 µs/line aggregate, lock-free |

**The filtered number is the one that matters.** Per-subsystem targeting is only
usable if the subsystems you are *not* watching cost nothing, and 0.7 ns is that.
Each call site resolves its category once through a function-local static, then
tests one relaxed atomic load — so the arguments are not even evaluated when
suppressed. `elog::solo(cat)` streams one subsystem at every level and drops the
rest to warnings and errors.

**`elog`, not `log`:** a namespace named `log` makes every unqualified `log(x)`
ambiguous against `::log` from `<cmath>`, which broke `third_party/imgui` as soon
as both landed in one TU.

**Loss is counted, not hidden.** `evicted()` is exact (written − slots) and the
console shows it; a ring that silently omits the line you are hunting is worse
than one that admits losing 1 342. Records carry a sequence stamp checked before
and after the copy, so a reader that gets lapped mid-record discards it rather
than displaying a splice of two writers.

**TWO CONSOLES, ONE RING.** `Category` carries an `Audience`, because two
different people read logs. A game builder wants to know that THEIR content or
script is wrong; an engine debugger wants extraction phases, the job pool and
allocator growth. `elog::visibleToGame` is the rule, and its asymmetry is what
makes the split safe to get wrong: **info-level chatter is an allowlist
(`markGameFacingDefaults`), but warnings and errors from EVERY category always
reach the game console.** A tag nobody remembered to mark can therefore cost
noise or silence at info level and can never hide a failure from the person whose
build is broken. `panels/console_panel.h` is the game console;
`panels/internal_console_panel.h` is the engine instrument (subsystem targeting,
ring health) and is off by default.

**Engine detail is demand-driven in the editor.** The Internal Console is off by
default and a game developer is never meant to open it, so the 117 Info/Success
call sites were being formatted, ring-written and mirrored to stdout for a window
nobody had open, for the whole session. `armDemandGating()` (called by the editor
AFTER init, so boot logging is never lost) makes ENGINE categories record detail
only while something is watching; the panel `acquireWatch()`/`releaseWatch()`es on
its open/closed transition. Three properties that are not negotiable:

* **Warnings and errors are never gated.** The gate can only cost detail. One that
  could hide a failure would be a bug generator and nobody would trust the log
  again after the first time it ate one.
* **Game categories are untouched.** They feed the other console, which is always
  live; silencing a game's own scripts because an engine panel is shut would be
  indefensible.
* **Per-category targeting survives a sleep.** Solo Physics, close the panel,
  reopen: the Solo is still there. `idleQuiet`/`wakeVerbose` are IDEMPOTENT for
  this reason — the first version was not, and a second sleep saved the QUIET mask
  over the real one, permanently destroying what waking up restores.

The cost is real and stated in the UI, not hidden: lines from before you opened
the panel were never recorded, so a bug noticed late has no run-up. The answer is
the visible "Keep recording" pin (`pinVerbose`) and a reproduction.

**MEMORY ORDERING — the two places the first version was wrong.** Both were
data races by the standard that would only misbehave on weakly-ordered hardware,
i.e. every ARM64 phone this engine is aimed at:

* `Category::name` was a plain `const char*` written AFTER
  `count.fetch_add(acq_rel)` had already published the slot. A concurrent
  `category()` could observe the bumped count, index the slot and read `name`
  with no happens-before edge covering that write. It is now
  `std::atomic<const char*>`, published last with release and acquire-loaded by
  every reader; a null name means "reserved, not filled", and skipping it
  degrades to claiming a second slot for the same tag — which is the benign
  duplication the design always accepted.
* The in-progress poison (`stamp.store(0)`) was relaxed, so the field writes
  after it could become visible FIRST. A reader holding the previous sequence
  would then pass its first stamp check, copy bytes from the new record, and pass
  the re-check as well — returning a splice of two records and believing it. A
  `release` fence after the poison, paired with the reader's existing `acquire`
  fence, closes it: if a reader saw any new word, its re-check must see at least
  the poison. The final publish was always correctly ordered; this half was not.
* **And the deeper version of the same finding: the PAYLOAD was plain.** Ordering
  the poison correctly does not stop `s.msg` being a plain write racing a plain
  read — this is a seqlock, and the memory model has no way to spell "a racy read
  I will discard". It is UB, and TSan reported it nine times once the test grew a
  concurrent reader. The record is now copied through a local and published as
  RELAXED ATOMIC WORDS (`Rec` / `Slot::w`), which is well-defined under a race and
  compiles to the same load/store instructions on arm64 and x86. Suppressing it
  was the alternative and was rejected: a permanently red sanitizer lane is worse
  than the bug it reports, because it teaches everyone to stop reading it.

  Two side effects worth knowing. The sequence is now reserved AFTER formatting,
  so the window a reader can catch mid-write is a memcpy rather than a
  `vsnprintf` — much narrower, and a timestamp taken before reservation means seq
  order and timestamp order can invert by a hair. And **TSan detection here is
  window-dependent**: the fixed version reporting zero is consistent with being
  race-free but is not what proves it. What proves it is that every shared access
  is an atomic or ordered by one; the nine reports on the pre-fix code are the
  evidence that mattered, and a clean run on its own would not have been.

**Category overflow is a named bucket, not slot 0.** Past 63 distinct tags the
first version returned `&cats[0]` with no diagnostic, so the 64th tag inherited
slot 0's mask, bumped slot 0's counter and displayed under slot 0's NAME — a
kit's lines appearing to come from the renderer, and impossible to target or
silence on their own. That defeats the one feature the file exists for. The last
slot is reserved as `(categories exhausted)`, the pooling is counted
(`overflowHits()`) and reported once with the tag that first overflowed.

**There is no `clear()`.** Both consoles move a `viewFrom` sequence instead, which
needs no coordination with writers at all. The version that existed zeroed every
stamp under no lock, so a record whose publish landed after its slot was zeroed
survived while one that landed before did not — a clear that was not atomic across
the ring, stated nowhere, and with no callers.

**THE SHIPPING POSTURE.** `elog::quietForShipping()` drops ENGINE categories to
warnings and errors and leaves GAME categories alone — which is the payoff for
`Audience` existing. A released build must not print `Loaded material: X -> shader
Y (3 blocks, 2 textures, features 0x5)` into the player's log (there are 117
Info/Success sites in the engine), and it must not silence a game that uses our
logger as its own. `engine_player` calls it before `init()`.

Deliberately **not** a stdout switch: the ring is memory-only, so turning the
mirror off would leave a shipped build with no persistence and a crash report with
nothing in it. 0.12 µs a line is a fair price for the only log that survives.

`watchAll()` resets the sticky default as well as the existing categories —
"watch all" has to include subsystems discovered later, or a dev clicks it in the
Internal Console and everything registering afterwards stays silent while the UI
claims otherwise. That omission was caught by an unrelated assertion in
`logger_test`, which is the argument for having the default be observable at all.

**What does not belong here:** per-item telemetry. Ten thousand "this draw did X"
events a second is a trace, not a log — that is the profiler and the submit
counters. `LOG_TRACE` compiles to nothing unless `ENGINE_LOG_TRACE` is defined.

**Windows include hygiene.** The `#define WIN32_LEAN_AND_MEAN` / `NOMINMAX` pairs
in this subsystem are `#ifndef`-guarded. `NOMINMAX` is imposed globally by the
top-level CMakeLists (suppressing a macro is safe to force on anyone);
`WIN32_LEAN_AND_MEAN` deliberately is NOT, because it changes what `<windows.h>`
brings in and forcing a reduced header on third-party code broke bgfx's vendored
PIX headers. Each translation unit that includes `<windows.h>` states its own
choice, which is where that decision is visible.
