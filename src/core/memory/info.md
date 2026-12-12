---
status: as-built
tier: hardened
verified: 2026-12-12
covers:
  - src/core/memory/
tests:
  - tests/mem_test.cpp
  - tests/arena_test.cpp
  - tests/stress_swarm.cpp
  - tests/stress_churn.cpp
---
# mem:: — the engine memory manager

Tagged heaps over a 2MB-block OS backend (mem.h has the full layer diagram).
Same philosophy as engine::jobs: **the OS is a boot/growth-time concern,
never a frame concern**. MemoryChannel's `map events` per frame is the
enforcement metric — steady state must be 0 (verified live: 49 lifetime map
events at boot, unchanged across minutes of play).

## How provenance works (the 2MB trick)
Every region we map is 2MB-aligned, so `ptr & ~(2MB-1)` lands on a
`BlockHeader` naming the owning heap — O(1) free/realloc routing with zero
per-allocation metadata. A lock-free-read registry of live block bases
answers "is this pointer ours at all"; a miss means FOREIGN memory
(allocated before routing, or by a dylib's system new) and forwards to
std::free/std::realloc.

## Allocators
- **TLSF** (third_party/tlsf, vendored) per tag heap; grows 2MB at a time; blocks stay mapped,
  but `mem::trim()` (once a second) gives an idle empty block's pages back (`os::discardPages`),
  all but those TLSF writes: its control structure (6.5 KB, two 4 KB pages) and the free block's header (BUG-0302).
- **Large path** (>= 1MB): dedicated aligned mapping, unmapped on free. Every
  mapping is `engine::os::mapAligned` (`src/core/os/`): mmap, or VirtualAlloc.
- **FrameArena** (core/frame_arena.h) stays the per-frame linear allocator.

## Routing — who lands where
| Source                     | Mechanism                                | Tag |
|----------------------------|------------------------------------------|-----|
| C++ new/delete (all TUs)   | global override (global_new.cpp)         | MEM_SCOPE, default Core |
| C++ new/delete in libeng   | system malloc (capi/eng_global_new.cpp), counted, not tagged | — |
| Jolt                       | JPH::Allocate/… fn ptrs (jolt_plugin.h)  | Physics |
| bgfx/bx                    | bx::AllocatorI (renderer.cpp)            | Rendering |
| Lua                        | lua_newstate alloc fn                    | Scripting |
| flecs                      | ecs_os_set_api at static init (runtime.cpp) | ECS |
| SDL3 (window backend)      | SDL_SetMemoryFunctions (sdl3_platform.cpp) | Platform |
| GLFW (window backend)      | not routed (deleted by WO-103)           | — |
| ozz                        | SetDefaulAllocator [sic] at runtime init | Animation |
| miniaudio                  | engine config allocationCallbacks        | Audio |
| ImGui                      | SetAllocatorFunctions (imgui_bgfx.cpp)   | Editor |
| Recast/Detour              | rc/dtAllocSetCustom (nav_service.cpp)     | NavBake (Recast, Detour TEMP), Nav (the navmesh) |
| AsyncLoader thread         | MEM_SCOPE(Assets) around the worker loop | Assets |
| Tick command/intent buffers, command ring | MEM_SCOPE(Sim) on the growth path (sim_command.cpp, sim_intent.cpp, runtime_sim.cpp) | Sim |
| Takes (record, loaded take, encode/decode) | MEM_SCOPE(Replay) around the appends only (take.cpp, runtime_sim.cpp) | Replay |

**Not routed, and known:** GLFW (3.5 vendored, `glfwInitAllocator` exists and is
unused) and SDL3 (`SDL_SetMemoryFunctions`). Both are the WINDOW backend, both
allocate at init and window creation rather than per frame, and only one of them
is compiled into any given build. Deferred as one item rather than half-done:
fixing GLFW alone leaves the same hole for whichever backend ships. See
`open-questions.md`.

**Nav, Sim and Replay have tests.** `nav_test` asserts the navmesh lands on
`Tag::Nav` and the bake's scratch on `Tag::NavBake`, which ends empty.
`sim_replay_test` §2b asserts `Sim` and `Replay` hold live bytes AND make zero
allocations across 100 warm recorded ticks — the steady-state property, not only
the attribution. Every other row in this table is a claim with nothing behind it — a dependency bump that changes a
hook's shape would pass CI silently. The check is cheap for any library with a
trivial construct-one-object path.

`MEM_SCOPE(tag)` pushes a thread-local tag; every untagged allocation under
it (std containers included) is attributed. Scopes must not straddle a
jobs::wait() (fiber-backend rule — see core/jobs/jobs.h).

## The switch
`ENGINE_MEM_ROUTE=1` (default) routes global new/delete through mem::.
Build with `-DENGINE_MEM_ROUTE=0` for AddressSanitizer / leaks / Instruments
runs — allocations keep system provenance, counters keep counting.

## Kit boundary rule (until the shared-core fix)
Kit dylibs keep the SYSTEM operator new. Kit-allocated memory freed engine-
side is safe (registry miss → std::free). The reverse — an engine-allocated
std::string/vector resized or destroyed inside a kit — would hand a TLSF
pointer to libc++ free() and corrupt: kits must mutate engine state through
the C API, never by resizing engine-owned containers in components. Fixed
properly by making the engine core a shared library (Future Work).

`libeng`, the shared C API library, is on the same side of this line as a kit:
its global new is the system allocator (BUG-0108, `src/capi/eng_global_new.cpp`).
