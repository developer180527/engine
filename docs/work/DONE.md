---
status: reference
---
# Finished work orders

One line each. `python3 scripts/work_orders.py archive` moves finished orders
here and deletes their files. To read an old order, see "Old pages" in
[docs/README.md](../README.md).

| order | title | done |
|---|---|---|
| WO-001 | Work-order board | 2026-09-30 |
| WO-002 | A skinned glTF fails loudly instead of cooking as a static mesh | 2026-09-30 |
| WO-003 | One command to regain context — `brief` | 2026-09-30 |
| WO-004 | The roadmap stops lying about where we are | 2026-09-30 |
| WO-005 | "Reveal in Finder" works per OS instead of running `open` everywhere | 2026-09-30 |
| WO-008 | game_module.h stops claiming a static-link path that does not exist | 2026-09-30 |
| WO-009 | ImportedScene — design the engine's own import format | 2026-09-30 |
| WO-010 | ImportedScene type, fake front end, and contract test | 2026-09-30 |
| WO-011 | One cook back end — ImportedScene to cooked assets | 2026-09-30 |
| WO-012 | cgltf front end (static), retiring cookGltf | 2026-09-30 |
| WO-013 | Assimp front end (static and skinned), retiring cookStatic/cookSkinned | 2026-09-30 |
| WO-014 | glTF skins and animations, supported for real | 2026-09-30 |
| WO-015 | Animation takes engine types, not Assimp types | 2026-09-30 |
| WO-016 | Offline clip cooker — no clip is cooked at runtime | 2026-09-30 |
| WO-017 | Cook library split — the runtime never links the cook stack | 2026-10-01 |
| WO-018 | Runtime loads cooked assets only — a missing one is a cook job, not an inline parse | 2026-10-01 |
| WO-019 | Retained scene P3a — table, ids, lifetime, rebuild-and-diff | 2026-10-01 |
| WO-020 | Write the retained-scene design into the renderer programme (§9) | 2026-10-01 |
| WO-022 | Decision records — the "why" survives the person | 2026-10-01 |
| WO-024 | Runtime GPU-backend choice written down as an RHI requirement (not built on bgfx) | 2026-10-05 |
| WO-029 | Saving a scene never drops a mesh reference it failed to load | 2026-09-30 |
| WO-032 | The opaque pass sets both cull bits, which is undefined on D3D11 and Vulkan | 2026-09-30 |
| WO-033 | Every camera renders the world mirrored left-to-right | 2026-10-06 |
| WO-036 | A real skinned glTF, cooked and animating in the editor | 2026-09-30 |
| WO-037 | Fuzz the import front ends; nothing in them may crash the cook worker | 2026-09-30 |
| WO-038 | CI green on every leg, and red is noticed | 2026-11-27 |
| WO-039 | A deep node tree must not crash an import; depth is input too | 2026-09-30 |
| WO-040 | A rig over the bone limit is refused, not silently truncated | 2026-09-30 |
| WO-041 | Ledger the bugs fixed on 2026-09-30 that have no entry | 2026-09-30 |
| WO-042 | Re-verify the stale docs, the asset cook architecture first | 2026-09-30 |
| WO-043 | The fixed step reads no wall clock (audit DET-01) | 2026-09-30 |
| WO-044 | The ABI compatibility test defends every API group (audit ABI-03) | 2026-09-30 |
| WO-045 | A catch-up frame's look motion is spread over its steps, not given to the first | 2026-10-01 |
| WO-046 | Four upward includes out of the layer cycle (core, components, render, systems) | 2026-10-01 |
| WO-047 | Scene serialization stops reaching into runtime services; the module graph is gated acyclic | 2026-10-01 |
| WO-048 | Collision events without archetype churn; Sim.post stops growing faster than the world | 2026-10-01 |
| WO-049 | Jolt contacts are collected per thread, not under one mutex | 2026-10-01 |
| WO-050 | An empty game costs nothing — capacity grows with content, never reserved for it | 2026-10-01 |
| WO-051 | A kit-ABI component that changes meaning refuses old kits, instead of loading them | 2026-10-06 |
| WO-052 | CollisionEvents v2 — a plain-data view into an engine-owned contact stream | 2026-12-01 |
| WO-053 | Skeletons up to 1 024 bones — a bone map per mesh section, splitting what touches more than 128 | 2026-12-01 |
| WO-056 | RHI G2 prerequisites — the reading and decisions the first triangle needs | 2026-10-12 |
| WO-057 | The RHI's home — a module that builds, tests and ships without the engine | 2026-12-01 |
| WO-058 | A Vulkan CI lane — software driver plus validation layers, before the first backend commit | 2026-12-01 |
| WO-061 | The engine paces its own frames, and draws none without a reason | 2026-12-03 |
| WO-062 | bgfx is sized for what the host draws, not for its defaults (about 49 MB down to about 21 MB) | 2026-12-02 |
| WO-063 | Small idle-cost bugs: a program reference leaked at shutdown, `engine_cook --help` cooks, boot does work twice | 2026-12-02 |
| WO-071 | A component schema registry and one generic scene serializer, with unknown components kept | 2026-11-26 |
| WO-072 | One change stream per registered component — free without subscribers, merged per read | 2026-11-28 |
| WO-073 | The world through the C API — entities, components, queries, systems, blobs — and flecs off the boundary | 2026-11-28 |
| WO-074 | Physics as a provider behind a C table — Jolt and the null provider implement EnginePhysicsProviderV1, the engine keeps the sync with the world (DR-0038) | 2026-11-30 |
| WO-075 | The renderer contract as headers, with a conformance suite the null renderer passes first | 2026-11-30 |
| WO-076 | A provider registry — providers chosen by name from one list, an unknown name refused | 2026-11-26 |
| WO-078 | The engine's own job scheduler — work stealing, priorities, an I/O lane, scratch memory; measured and fuzzed | 2026-11-14 |
| WO-085 | Provider manifests and platform tables — each provider declared once, built only where it can run | 2026-11-26 |
| WO-086 | The provider resolver — per-target choice in project.json, refused by name at engine_build | 2026-11-26 |
| WO-087 | Providers kept apart — engine services between them, one create context, no globals | 2026-11-27 |
| WO-088 | Test what ships — the static shipped player built and run in CI, per platform and selection | 2026-11-27 |
| WO-089 | librhi's backend order from project.json, and device capabilities refused by name | 2026-11-27 |
| WO-091 | The cooked scene carries every component — the shipped player loads through the schema registry, not a fixed 256-byte record | 2026-11-26 |
| WO-092 | The cooked scene loads as fast as the fixed record did — a schema-driven binary payload, read straight into components | 2026-11-28 |
| WO-093 | Conformance suites run against the providers a shipped player links | 2026-11-27 |
| WO-094 | C kits in the editor and engine_player — the manifest loads C modules, and Play is a C world | 2026-11-29 |
| WO-095 | The C++ wrapper over the C world API — RAII handles, Result, typed components — so C++ kits and providers stop reaching into flecs | 2026-11-29 |
| WO-096 | The FPS and AI kits on eng.hpp — the C API grows what they use, then they deal damage through the C combat kit | 2026-12-02 |
| WO-097 | Two entities sharing a stable id — found, refused or renumbered, never resolved to one of them in silence | 2026-11-30 |
| WO-109 | Wrong C and C++ calls are refused, not crashes | 2026-12-03 |
| WO-111 | The API reviews' findings are settled | 2026-12-04 |
| WO-101 | Take the upstream bug fixes our third-party pins are missing, in risk order | 2026-12-02 |
| WO-108 | A hostile or broken script cannot take the game down | 2026-12-04 |
| WO-112 | The C++ wrapper and the C client keep the API's rules — ownership, world identity, kit descriptors, once-only logging | 2026-12-04 |
| WO-113 | The C API enforces what its headers promise — engine-written components are read-only, an unknown run_after is said | 2026-12-04 |
| WO-114 | A stale entity handle is refused for ever, and names one world | 2026-12-04 |
| WO-115 | The draw key's id limits are refused where ids are made, not truncated in release builds | 2026-12-04 |
| WO-116 | Fuzz the audio decoders — malformed WAV, MP3 and FLAC through createSound | 2026-12-04 |
| WO-117 | The cooker says what went wrong — unreadable sources, unreadable settings, hostile cache names, its own log | 2026-12-04 |
| WO-118 | Two machines cook the same bytes — macOS and Linux cook one corpus and compare, every night | 2026-12-04 |
| WO-104 | libgui in the engine build — pinned, built by cargo through CMake, on every CI leg | 2026-12-05 |
| WO-098 | Golden images of the bgfx renderer, read back through the contract's capture shape, before it moves | 2026-12-05 |
| WO-067 | Game UI (HUD, menus, cockpit panels) on libgui, never on editor code | 2026-12-06 |
| WO-127 | The build pipeline's stages, with every platform's rules in data | 2026-12-07 |
| WO-128 | Content read through one mount, writes only in the user folder, cooked content in packs | 2026-12-07 |
| WO-131 | The editor's Build window runs engine_build as a separate tool process | 2026-12-07 |
| WO-146 | The second renderer on wgpu — a provider beside bgfx, the forward pipeline ported pass by pass, each bgfx assumption removed where the port meets it | 2026-12-09 |
| WO-148 | The UI drawn by the wgpu renderer — the game's screen UI and panels now, the editor's through WO-100's `ui` part | 2026-12-09 |
| WO-147 | bgfx draws from Slang's output — one shader source for both renderers, `.sc` retired, slangc on every machine that builds bgfx | 2026-12-09 |
| WO-090 | The third renderer on librhi — a provider beside bgfx and wgpu, the forward pipeline ported pass by pass, each bgfx assumption removed where the port meets it | 2026-12-09 |
| WO-153 | A game's UI drawn by the librhi renderer — the screen UI and UI panels, compared with bgfx and wgpu | 2026-12-09 |
| WO-107 | Bad input is refused by name, not tolerated in silence | 2026-12-10 |
| WO-100 | The editor's UI (libgui) and viewports drawn through the renderer's ui part, with no GPU handle in the editor | 2026-12-11 |
| WO-110 | The API grows where games need it | 2026-12-12 |
| WO-105 | The editor on libgui — every panel at parity, then the default | 2026-12-12 |
| WO-106 | ImGui and ImGuizmo removed — one editor UI | 2026-12-12 |
| WO-103 | GLFW removed — one window backend | 2026-12-15 |
| WO-143 | Determinism in levels — replay across processes, any thread count, Mac equals Linux; each level a guarantee with its proof | 2026-12-16 |
| WO-159 | A coverage lane — what the unit lane runs, measured, per folder, on one Linux leg | 2026-12-19 |
| WO-144 | An asset's identity travels with it — a committed sidecar holds its UUID, the database is a cache, prefabs referenced by UUID | 2026-12-19 |
