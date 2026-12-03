---
status: plan
covers:
  - include/engine/
  - src/runtime/platform/
---
# ----DRAFT------ The engine's public C API and what we promise about it

> **----DRAFT------ Nothing here is built, linked or promised.** Written
> 2026-11-05, for review. The headers are in
> [`engine-api-draft/eng/`](engine-api-draft/eng/engine.h), deliberately outside
> `include/`, so nothing can depend on them by accident. Every file carries the
> `----DRAFT------` tag and `ENG_API_DRAFT`. Both come off at version 1.0, and
> the promise below starts then.

## 1. The idea

**One C API is the engine's only public boundary** (decided by the owner,
2026-11-06, DR-0028: C, so that any language can bind to it and it stays stable
across compilers). Programs, kits, the editor,
the tools and every language package use it. The C++ layer is a thin wrapper over
it, the way librhi is built.

```
 your game        kits       Python  Swift  JS/WASM  Rust     editor, tools
     │             │            └──────┴──────┴───────┘             │
     │             │              generated from the headers        │
     └─────────────┴──────────────── eng* C API ────────────────────┘
                                         │        ← the promise stops here
                          core (private) + providers (chosen)
```

Because everything stands on the same API, keeping that API stable keeps
everything built on it stable.

## 2. What we promise, from 1.0

Across every later version, major ones too (DR-0041):

| Promise | Meaning |
|---|---|
| **Source** | A program or kit that compiles today compiles against any later version. |
| **Binary** | A kit or program built today runs on any later version, without rebuilding. |
| **Behaviour** | A documented behaviour does not change for a kit built before the change. A bug fix that some code might rely on goes in the release notes. |
| **Data** | A scene or project saved today loads in every later version, including later major versions, through migrations. |

**Covered:** the `eng*` functions, their structs and enums, the common components
(`core.*`), the engine's service tables (`engine.*`), and the scene format.

**Not covered:**
- everything else in the engine: core internals, flecs, bgfx, all of `src/`;
- the C++ provider contract for renderers (DR-0006 stands: a renderer's shape is
  still changing, so renderers are compiled from source against each version);
- anything marked experimental (§6);
- the binary layout of the C++ wrapper's classes: it is headers over the C API,
  so it is compiled into your program.

**A binary is tied to its platform.** A kit built for macOS
arm64 does not run on Windows; that is what rebuilding for each platform is for.
Struct sizes differ on 32-bit web, where pointers are 4 bytes. Generated bindings
use the right layout for each target.

## 3. The rules that make the promise possible

Few rules, all checkable. Most are already paid for in
[`extension-model.md`](../architecture/extension-model.md) and already used by
librhi, so one set of rules covers both libraries.

1. **Functions are never changed or removed.** A new need is a new function.
2. **Structs that can grow start with `struct_size`.** Zero is the default for
   every field, so `ENG_INIT` plus the fields you care about is always enough.
   The engine reads only `struct_size` bytes and treats the rest as zero.
3. **For a struct the engine fills, the caller sets `struct_size`** and the engine
   writes only that much. This covers the direction rule 2 cannot.
4. **The engine's components grow at the end only.** Every call says its size,
   and an older one keeps working (`eng_world.h`, "Sizes").
   **Other value types and structs passed in arrays can never grow** (`EngVec3`,
   `EngFieldDesc`). They carry `reserved` words that must be zero.
5. **Enums are only appended.** Fields and arguments are fixed-width integers,
   because a C `enum`'s size varies. Treat an unknown value as "not for me".
6. **Handles are plain values with a generation, and zero means none.** A stale
   handle is refused with `ENG_ERROR_STALE_HANDLE`, not a crash.
7. **Every fallible call returns `EngResult`,** and `engGetLastErrorMessage` says
   why, naming things. No exceptions cross. Malformed input is refused.
8. **Nothing that other languages cannot read:** no C++ types, varargs, bitfields,
   unions or `bool`, and no implicit padding (checked on 64-bit and 32-bit).
9. **Strings are UTF-8 and copied** by whoever keeps them. Memory is freed by
   whoever allocated it.
10. **Each comment states its thread.** Windows are main-thread only.

**Today's API breaks rule 8 and would need to change:** `engineUiText` is varargs,
and `EngineRaycastHit` and many calls use `bool`.

## 4. The two ways to reach it

**A program links the library.** The shared library exports `eng*` symbols and
nothing else, with everything private hidden; static linking works too.

**A kit asks by name.** A loaded kit exports one function, `engModuleEntry`, and
receives `get_proc`. A small generated stub calls `get_proc("engCreateEntity")`
and so on at load, so kit source calls `engCreateEntity` like any other function.
A kit linked into a game (the only path on iOS, consoles and the web) skips the
stub and calls the symbols directly. The source is the same.

**Why by name instead of today's table.** Today's `EngineApiTableV1` must freeze
every group's size and offset forever, which is why `physics2` exists. Asking by
name has no layout to freeze, and a new function can sit next to its relatives.
Vulkan and OpenGL work this way.

## 5. What the draft contains

| Header | Calls | Holds |
|---|---|---|
| `eng_base.h` | 2 | versions, results, value types, handles |
| `eng_engine.h` | 17 | create, pump, `engStep`, `engRun`, log, memory, jobs, crash notes |
| `eng_window.h` | 26 | capabilities, monitors, windows, native handles, embedding, events |
| `eng_view.h` | 8 | which camera appears where; offscreen capture |
| `eng_input.h` | 7 | actions, custom input sources, replayable intents |
| `eng_world.h` | 31 | entities, component schemas, queries, systems, change stream, blobs |
| `eng_components.h` | 0 | the common vocabulary (first few, to show the shape) |
| `eng_asset.h` | 8 | load by name, or make meshes, textures and materials in code |
| `eng_module.h` | 3 | kits, providers, and services of any kind |

That's 102 functions. It should stay small: **gameplay features are services,
not core calls.** Physics is the worked example (`EngPhysicsV1`). Audio, animation,
navigation, debug draw and networking follow the same pattern, and each can grow
or be absent without touching core.

**Who owns the loop:** your program. `engStep` does one frame and returns; it never
pumps events and never blocks on a minimised window. `engRun` is a convenience
built from the same calls, and is refused where a loop may not block (web, iOS).

**Windows:** [`examples/apollo.c`](engine-api-draft/examples/apollo.c) is the test
case: fullscreen windows per monitor, a smaller DSKY window, one simulation, a
real switch panel through an action, and the same cameras in one window when
there is only one screen. A fullscreen-only game sets the mode and
`ENG_WINDOW_NO_USER_MODE_CHANGE`.

**Kits get smaller.** [`examples/kit.c`](engine-api-draft/examples/kit.c) is a
whole kit: one description and the same calls as a program. No `IEnginePlugin`, no
engine or flecs includes, no compiler match. A component's schema is checked by
name when it registers, which replaces the compiler fingerprint and layout hash.

**Components are plain bytes.** That is what lets Python and JS see them as arrays
without copying, and what removes the kit-unload crash class (component hooks
compiled into a kit). The cost: a kit component cannot hold a `std::vector`. It
keeps that in its own storage, keyed by entity.

**Writing is declared.** Writing through a raw column would be invisible to the
change stream, so a query declares `ENG_ACCESS_WRITE` and every row in that column
counts as changed. A provider may see a row that did not really change, and never
misses one that did.

**Proposed after review (2026-11-06), in the headers, marked "proposed":**
- **Marked writes.** `ENG_ACCESS_WRITE` alone would make physics, which writes
  every body's transform each step, report every row: the renderer would
  re-upload all objects every frame though most are asleep, which is the
  opposite of what the stream is for (WO-019). `ENG_ACCESS_WRITE_MARKED` plus
  `engMarkChanged(iter, term, first, count)` reports only the rows a system says
  it changed. `ENG_ACCESS_WRITE` stays as the safe default.
- **Merged changes.** Between two reads an entity appears at most once per
  stream: changed many times is one CHANGED, added then removed is nothing, and
  an entity id is not reused while a stream could still report it.
- **Engine-owned variable-length data.** A component is still plain bytes, but a
  field may be an `EngBlob`: bytes the engine owns (`ENG_FIELD_BLOB`,
  `engCreateBlob`, `engGetBlob`, `engSetBlob`), saved with the scene, migrated,
  freed with the component and readable from every language. Without it, a list
  (a script path, a spline's points) lives in a kit's own storage, which
  nothing saves, migrates or sees. Contacts did not need one: they are not
  saved, and live one step, so WO-052 made them an engine-owned stream read by
  `engGetContacts`, with `core.CollisionEvents` as plain counts into it.
- **More field types**, appended before anyone binds the enum: 8- and 16-bit
  integers, VEC2, VEC4 (and colours), MAT4.

## 6. How it changes over time

- **Versions.** `0.x`: nothing promised, any minor may break. `1.0`: the promise
  starts. Every later version only adds, major ones too: nothing is
  removed (DR-0041).
- **Experimental work** goes in a service with an `experimental.` prefix, so using
  it is visible in your own code, and it can change freely. Moving out is how
  something gets promised.
- **Services version by name:** `engine.physics.v1` only grows at its end. A real
  break is `engine.physics.v2`, and a provider can offer both.

## 7. Keeping the promise honest

A promise nobody checks decays, so each of these fails CI:

1. **One description, generated from the headers:** a script reads them through
   Clang into `api.json`. Bindings, the kit stub, docs and the checks all use it,
   so agents can read it too.
2. **A record of 1.0.** Every function, signature, struct offset and enum value is
   compared with the recorded release. Removing or moving anything fails; adding
   passes. (`kit_abi_headers.py` and `api_abi_compat_test.cpp` are the start.)
3. **Old binaries stay in the tests.** A kit and a program built against 1.0 are
   kept and run against every later build. This is the only direct check of the
   real promise.
4. **The exported symbol list** contains `eng*` and nothing else.
5. **A conformance suite in another language.** Python drives the API with no C++
   help, which proves the claim the way the Rust suite does for audio providers.

## 8. Other languages

| Language | How | Note |
|---|---|---|
| **C++** | a header-only wrapper: RAII handles, `Result`, typed components | hand-written, small |
| **Python** | generated `cffi` module; query columns as NumPy arrays | per-entity loops in Python will be slow; batches and kits are the fast path |
| **Swift** | a generated module map plus a thin Swifty layer; `engAdoptNativeWindow` for SwiftUI | `engStep` from a display link |
| **JS** | the engine compiled to WASM with generated TypeScript; `engStep` from `requestAnimationFrame` | needs the WebGPU renderer; 64-bit entity ids are `BigInt` |
| **Rust** | generated `-sys` crate plus a safe layer | matches librhi's plan |

A system written in Python or JS can register like any other, but only runs on the
main thread and never in parallel. Each language's own rules decide that (Python's
GIL, the browser's threads).

Tools get **a separate library** with its own promise (`engine_tools`: import,
cook, build), so nothing development-only can reach a shipped game.
`engLoadModule` is the one development-time call in this API. A shipped game keeps
the symbol, returns `ENG_ERROR_UNSUPPORTED`, and has no loader inside.

## 9. What happens to today's API

| Today | Becomes |
|---|---|
| `include/engine/engine_api.h`, `EngineApiTableV1` | kept and filled, unchanged, until the question in §11 is answered |
| `EngineRuntime`, `engine.h` | internal; the C++ wrapper replaces them for users |
| `IEnginePlugin` | internal, for first-party code only (`provider-abi.md` seam C) |
| `game_module.h` | replaced by `eng_module.h` |
| `IPlatform`, `IToolWindow`, `wsi::` | one internal backend behind `EngWindow`; the editor uses the same public windows |
| `EngineAudioProviderV1` | stays as the audio provider's contract, found as a service |

**Order, each step leaving a working engine:**
1. Agree on this draft and the open questions.
2. `engStep` as the primitive, and main-window control on today's internals. This
   is useful immediately and proves the frame and window sections.
3. The world half over flecs, with the `engine_runtime` tests driving it.
4. Multiple windows and views.
5. `api.json`, the generated stub, and one real kit ported. Then Python.
6. Every first-party kit, the player and the editor on the API. **Using it
   ourselves for real is what earns 1.0.**
7. 1.0: the tag comes off, and the record of §7.2 is taken.

## 10. What was checked on this draft

Compile-only, since nothing is implemented. Run by hand, not in CI.

- All headers and both examples compile (re-run 2026-11-06 with the proposals) with `-Wall -Wextra -Wpedantic -Werror`
  under Clang for AArch64 Linux, x86-64 Linux, x86-64 Windows (MSVC target) and
  32-bit WASM. Headers also compile alone as C99, and together as C++17.
- All 36 structs show no implicit padding on macOS arm64, x86-64 Linux and WASM.
  That check found three real cases, now fixed. On the MSVC target Clang reports
  padding between fields but not at the end of a struct, so that one gap remains
  for Windows.
- **Not checked:** real MSVC, whether any of this can be implemented as designed,
  whether generated bindings are pleasant to use, performance.

## 10a. What building the first part taught (WO-070, 2026-11-06)

`include/eng/` now holds the frame and the main window, implemented over
`EngineRuntime` (29 functions; `eng_step_test`, `eng_window_test`, `eng_exports`,
`eng_header_check`). What the draft could not be built as written, or had not
said:

1. **A window cannot appear after the engine has started.** The runtime binds
   its renderer to the window at start, so this version requires the window to
   be created before the first `engStep` (or the engine runs headless), and
   destroying the only window ends the run. The draft's "windows at any time"
   needs the renderer to start late and to survive a window going away; that is
   the multi-window step's first problem, not a detail.
2. **Size limits bind code too.** GLFW applies limits to the user's resizing
   only; a size set from code went past them (2000x2000 against a 1000x800
   maximum). The platform now clamps both. The header should say limits apply
   to `engSetWindowSize` as well.
3. **Window events come from comparing state, not callbacks.** A window has
   one callback per kind in GLFW, and ImGui and the input system already own
   several. After each pump the platform compares the window's state with the
   last and reports the differences; only a close is intercepted (chained), so
   it can be declined.
4. **Display modes cross in pixels, GLFW gives screen coordinates.** They are
   converted with the monitor's content scale. Exact on one-scale setups;
   worth a test on mixed-scale monitors before 1.0.
5. **Monitor ids** are small numbers that keep naming a display while it stays
   connected. `MONITOR_ADDED` / `MONITOR_REMOVED` are not produced yet.
6. **`interpolation_alpha` is 0**: the runtime does not expose its fixed-step
   accumulator yet.
7. **`log_fn` and `modules` are refused, not ignored.** The logger has no
   output hook, and kits still load from the project's manifest.
8. **`engRun` under `ENG_PACING_ENGINE` still pauses the simulation while the
   window is minimised** (today's behaviour), while `engStep` keeps it running.
   WO-061 decides which is right for the engine's own loop.
9. **The shared library is macOS-only for now.** Linux needs the engine built
   as position-independent code; Windows exports only `dllexport` symbols, so
   the property already holds there. A program on the shared library cannot
   load today's kits, which resolve engine symbols the library now hides: the
   kit side must move to `get_proc` (§4) before a shared engine can host kits.
10. **Validating a project path must not create it.** `ProjectContext::load`
    creates a project's folders, so existence is checked first.

## 10b. What building the world taught (WO-073 part 1, 2026-11-28)

`include/eng/eng_world.h` now holds entities, components by schema, one-entity
access, batched queries and the change stream, implemented over flecs in
`src/capi/eng_world.cpp` (`eng_world_test` in plain C, `eng_world_scene_test`,
`eng_query_bench`). Systems and blobs followed (§10c), then modules and the
first C kit (§10d).

1. **One world, the engine's own.** `engCreateWorld` hands out the simulation
   world, and a second one held at once is refused. `engDestroyWorld` releases
   the handle (its queries and streams end) and leaves the entities, because
   the world lives as long as the engine. More worlds need the runtime to own
   more than one, which it does not.
2. **A component registered from C is a real scene component.** It gets a
   scene schema built from its field list (`scene/dynamic_schema.h`), so it
   saves and loads field by field under its name. It is also classified as
   simulation state and hashed field by field, so padding never reaches the
   determinism gate. That needed a context pointer on the sim hash's
   function, because one function serves every C layout.
3. **The component table lives in the world, not the handle.** The sim hash
   keeps a pointer into it, so it must outlive any handle: it is a singleton
   of the world (exempted from the hash, with that reason).
4. **ASSET and BLOB fields, and `migrate`, are refused by name.** Assets need
   the asset API's handles; blobs are the next step; a C migration needs the
   old layout, which a saved scene does not carry.
5. **The cost is nothing.** A query batch through the C API measured the same
   as the same terms on flecs directly: 0.45 against 0.44 ns per entity, at
   50 000 entities in 8 tables (release, this Mac). With a change stream
   watching the written component it is 32 ns per entity. That is the
   stream's per-entity merge (a hash map insert), WO-072's own cost, and the
   first thing to make cheaper if a provider watches a column that big.
6. **`core.Transform` is the only engine component exposed as bytes.** Its
   bytes are `EngTransform`'s. Others come as their C layouts are frozen in
   `eng_components.h`. (WO-096 part 1 added four: §10f.)

## 10c. What systems and blobs taught (WO-073 part 2, 2026-11-28)

1. **The phases are the plugin hooks, at their edges.** FIXED_UPDATE is where
   kits' `onUpdate` runs (each step, before physics, inside the command
   window and the authority check). UPDATE and LATE_UPDATE are the frame's
   `onFrame`, before every kit and after every kit. The plugin registry gained
   two edges for this, so the order survives kits loading and hot-reloading
   in any order. No new hook in the runtime's step.
2. **`run_after` names, not handles.** Systems run in creation order, moved
   only as run_after requires, so two kits' systems order by name without
   either linking the other. A name not created yet is not an error (kits
   load in any order). A cycle is, and so is a name in another phase:
   whichever system completes either one is refused, and the message names it.
3. **`parallel` is refused.** Running a system's batches on the pool needs the
   change stream's marks to be thread-safe. It comes with that, not before.
4. **A blob belongs to a field, and copying a handle copies the bytes.** The
   draft said "owned by the component that holds it". What made that exact:
   - one function settles a component's blob fields after every way its bytes
     can change: OnSet (add, set, load) and every row a query's WRITE column
     handed out, which fires no OnSet;
   - a handle another field already holds is copied, so duplicating an entity
     can never make two fields free the same bytes.
5. **Bytes, not handles, reach the hash.** Handles depend on creation order;
   bytes are the state.
6. **On disk a blob is base64,** under the field's name like every other
   field (`scene-format.md`). The schema registry is the process's and blobs
   are the world's, so a schema finds the store through a world singleton,
   never a pointer it captured.

## 10d. What modules and the first C kit taught (WO-073 part 3, 2026-11-28)

`include/eng/eng_module.h` holds `EngModuleDesc`, passed in
`EngEngineDesc.modules`; the combat kit is ported to it in
`samples/combat_c/` (`eng_module_test`).

1. **Four moments, two of them per world.** `on_load` and `on_unload` belong
   to the engine; `on_world_start` and `on_world_stop` to each world, so a
   world created again starts every module again. Start runs in list order,
   stop and unload in reverse.
2. **A failure undoes, and names the module.** The modules already started
   (or loaded) are stopped in reverse, and the error carries the message the
   module's own calls left. Components it registered stay registered: this
   version cannot unregister one.
3. **No world is created or destroyed from inside a callback.** Refused by
   name, like `engDestroyWorld` from inside a system.
4. **Services and `engLoadModule` are not in this version.** A module that
   requires services is refused by name. A C kit is linked in, and C++ kits
   still load from the project's manifest. So the editor and engine_player do
   not run a C kit yet: that needs the manifest loader to know C modules and
   the editor's Play world to be a C world (WO-094).
5. **The port needed nothing the API lacked.** Drain an inbox, change Health,
   tag the dead: a query, one system, and one-entity access inside the batch,
   with the structural changes queued. The C++ kit's event sweeper became a
   plain remove, and its editor slider has no C equivalent yet (no UI API).
6. **The dealer's contract is a header of names and layouts** with one inline
   function (`combatDealDamage`). Kits cooperate through components, found by
   name, as the C++ kits did through flecs.
7. **The boundary is now measured.** `engine_audit` KIT-01 follows includes
   through our own headers. 12 kit-facing files reach flecs today, all
   through `runtime/plugin.h`, `runtime/runtime.h`, `collision_events.h` or
   `game_module.h`. That is the list to empty. (`collision_events.h` left it
   with WO-052: plain data, no flecs. 11 files on 2026-12-01.)

## 10e. What loading C kits from a project taught (WO-094 part 1, 2026-11-28)

1. **Functions by name, generated.** `engGetProc` answers for every function
   the headers declare, and `eng_client.h` (generated by
   `scripts/gen_eng_client.py`, kept current by `eng_client_current`) gives a
   module a forwarding stub for each, filled at load. The C combat kit built
   this way exports one symbol, `engModuleEntry`, and needs nothing but the
   C library. This is §4's "asking by name", built: no table layout is frozen.
2. **The runtime cannot run a C module, so the C API is installed on it.**
   `src/capi` depends on `src/runtime`, so the kit host takes a factory from
   the C API (`engInternalHostCModules`). The editor now links the C API for
   that (a declared edge, `src/editor -> src/capi`).
3. **One C world per simulation world, held by whoever uses it.** The
   program's `engCreateWorld` handle and every C kit share it; it goes when
   the last lets go. In Snapshot mode (the editor's Play) each Play is a new
   world, and a new C world with it.
4. **What a kit made is the host's to remove.** Systems and queries remember
   the kit whose code created them; when it stops (Stop, a mid-play unload, a
   hot reload) they are destroyed whatever the kit's own `on_world_stop` did.
   Without that, a reloaded kit's old systems kept running beside the new.
5. **`on_load` gets no engine in a project.** The host owns the frame there,
   and the engine handle's one use in a module, services, is not in this
   version. A C kit that fails `on_world_start` stays listed and does
   nothing that session; the log names it.

## 10f. What exposing the engine's components taught (WO-096 part 1, 2026-11-30)

1. **Four more components cross as bytes, checked field by field.**
   `core.Camera`, `core.CharacterController`, `core.Light` and
   `core.MeshRenderer` are `EngCamera`, `EngCharacterController`, `EngLight`
   and `EngMeshRenderer` (`include/eng/eng_components.h`). Each C field is
   pinned to its engine field by `offsetof` and `sizeof` where the engine is
   built, so a reorder on either side is a build error naming both fields;
   swapping `EngLight`'s `range` and `intensity` showed it. `EngTransform` is
   pinned the same way now; it was only checked by size.
2. **A C++ `bool` is a flag byte, kept 0 or 1 on the way in.** The engine's
   components hold `bool`s, which C writes as `uint8_t`. Any byte but 0 or 1
   in a `bool` is undefined behaviour in C++, so `engAddComponent` and
   `engSetComponent` store any nonzero byte as 1. A query's WRITE column
   cannot be checked, and the header says to write 0 or 1. An enum outside
   its values is refused on the way in, and nothing changes.
3. **Defaults are the engine's.** `engAddComponent` with NULL gives what the
   editor gives a new component (a camera at 60 degrees, a 1.8 m capsule), not
   zeros. Before this, `Transform`'s identity was a special case.
4. **A name is not a component.** `Name` holds a `std::string`, so it cannot
   be bytes. `engGetEntityName` copies it to the caller's buffer and returns
   its whole length, like the count functions in `eng_window.h`, and
   `engSetEntityName` sets or removes it. `engFindComponent("core.Name")`
   says so.
5. **Runtime state has a flag.** `EngComponentDesc.reserved0` is now `flags`.
   Zero is still no flags, so nothing written against the old field changes.
   `ENG_COMPONENT_TRANSIENT` keeps a component out of scenes, as
   `SerdeTransient` does for C++ ones, while it stays simulation state
   (hashed, replayed). The same name registered with other flags is refused,
   naming both.
6. **What a kit cannot reach yet is everything not in the world.** A kit in
   a project gets no `EngEngine` (§10e, 5), so input, physics queries,
   character moves, debug draw, logging, sound and UI text, all of which the
   FPS and AI kits call through the old table, need calls that take the
   world. That is WO-096 part 2.

## 10g. What the calls beyond the world taught (WO-096 part 2, 2026-11-30)

1. **They take the world.** A kit in a project has only its `EngWorld*`, so
   `eng_input.h`, `eng_physics.h` and `eng_debug.h` take it, against the
   draft's `EngEngine*`. `engLog` takes nothing: logging is the process's.
2. **Under them is what the old table uses.** The runtime's `ScriptHost` and
   `InputManager`, found through the world's runtime and used only while the
   host is bound to that world. So a ported kit keeps its behaviour, the
   composing of character moves included. A test showed why that matters:
   without a stable id the host falls back to its direct path, where the last
   caller in a step wins, and two systems walking one character went half as
   far.
3. **Physics is not a service yet.** §5 says gameplay features are services,
   and physics the worked example. Module services are refused in this
   version, so rays and character moves are world calls. When services come,
   these calls can forward to one.
4. **Input came in two steps.** First the live device, as in the old table.
   Then the intents of the draft's `eng_input.h`: recorded with each step, so
   a replay gives them back (WO-111 step 3).

## 10h. What the rest of part 2 taught (WO-096, 2026-11-30)

1. **A C component's flecs id is each world's, and the scene schema was
   not.** The schema registry is the process's, and it kept the id of the
   first world that registered the component. In the editor, every Play is a
   fresh world, so the second Play with a C component in the scene aborted
   in flecs (BUG-0089), and the first never got the data. The schema now
   finds the component by name in the entity's world. Where it is not
   registered yet, the data is kept and saved back unchanged, and it is
   handed back when the kit registers there.
2. **A C kit never runs in the edited world.** The editor plays in snapshot
   worlds, and a C kit's `on_world_start` runs only there. So after a kit
   starts, its components are registered in the edited world too, as a C++
   kit's `onAttach` registers its own there. The inspector then draws a C
   component from the field list it was registered with, and Add Component
   lists the ones marked `ENG_COMPONENT_EDITOR_ADDABLE`.
3. **Editor-addable is not identity.** Two kits describe `combat.Health`,
   and only one says a designer adds it. So the flag merges, and only
   `ENG_COMPONENT_TRANSIENT`, which changes what is saved, must agree.
4. **Sound and navigation are no-ops today, and so are the calls.** No audio
   service is attached in a plain host, and nothing bakes the runtime's
   navigation mesh. `eng_audio.h` and `eng_nav.h` go where the old table
   goes, so a ported kit does exactly what it did: the AI steers straight.
   The tests plug in a navigation mesh and an audio service to see the calls
   work.
5. **UI text is the editor's, not the kit's.** The kits call it only from
   `onEditorUI`, a C++ kit's panel in the Plug-in Manager. A C module has no
   editor hook, so it is not in the C API. The AI kit's two lines (its name,
   and whether a navigation mesh is there) can be a log line.

## 10i. What the port taught (WO-096 part 3, 2026-11-30)

1. **A game is a kit too.** fps_shooter's own module used the kits'
   components as flecs types, so the swap was three ports, not two, and the
   game needed what kits had not: animation, cloning a template, a material
   by name, removing a rigid body.
2. **A clone is not a copy of bytes.** A template's copy needs a stable id of
   its own, or every command for it goes to the template. And it should have
   no interpolation history, or it is drawn sliding from the template's
   place. `engCloneEntity` does both, so a game never touches engine
   internals to spawn.
3. **No post-physics phase is needed** for an eye above a capsule: the
   controller's `foot_offset` is that, and physics then writes it itself.
4. **A headless comparison needs fixed steps.** `engine_player --fixed-step`.

## 11. Questions for the owner

1. ~~**One C API for everything, with C++ as a wrapper?**~~ **Answered
   2026-11-06: yes** (DR-0028).
2. **Asking by name instead of a frozen table?** Recommended: yes (§4).
3. **Old kits:** `kit-abi.md` promises the old table is filled indefinitely, but
   only our own kits exist so far. Recommended: **move them all, then retire the
   old table before 1.0**, while no third party depends on it.
4. **Plain-bytes components?** Recommended: yes, despite losing `std::vector` in
   kit components (§5).
5. **Prefix:** the draft uses `eng` / `Eng` / `ENG_`, so it cannot clash with
   today's `engine*`. Fine, or does the engine get a proper name first? A name is
   much harder to change after 1.0.
6. **Providers beyond audio:** the draft keeps renderers on source only (DR-0006)
   and allows physics to become a binary service later. Is that the right line?
