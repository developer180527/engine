---
status: as-built
verified: 2026-12-26
covers:
  - modules/assetlib/src/cook/*.cpp
  - modules/assetlib/src/ddc/*.cpp
  - modules/assetlib/src/task_graph.cpp
  - src/assets/cookers/
  - src/tools/engine_cook.cpp
  - src/tools/engine_cook_worker.cpp
tests:
  - tests/cook_infra_test.cpp
  - tests/cooker_test.cpp
  - tests/fuzz_ddc_manifest_test.cpp
---
# Offline Asset Cook Architecture

> **Status:** Sections 1–5 and 7 document the architecture **as built** — content-
> addressed DDC, process-isolated workers, and the cost-weighted task graph are
> all in the build and exercised by `ctest -L unit`. Section 6 (*cookers as
> transformation graphs*) is the **target** architecture, not yet started; it is
> written down here because the rule that governs it (§6.2, stage-boundary
> economics) is the part most likely to be got wrong by a well-meaning future
> change. Section 8 records what we deliberately did **not** build, and why.
> The *import* side (how a source file becomes something a cooker can emit) is
> §2.1, and in detail in `docs/plans/imported-scene.md`.

## 1. The reframe: cooking is a caching problem

The naive cooker walks every asset and compresses it here, now, on all cores.
That model makes every machine redo the entire studio's compression work, and
it melted a laptop (`engine_cook fps_shooter`, 8 minutes, all 12 cores pinned).

Every production cooker is built on one observation instead:

> The cooked output of an asset is a **pure function** of
> (source bytes ⊕ cooker identity ⊕ cooker version ⊕ settings).

Hash those inputs and the hash *names* the output. Cooking then means: compute
the key, and if anyone — you, a teammate, CI — has already produced that
output, fetch the finished blob instead of recomputing it. At studio scale most
of a cook is cache hits: the 8K texture is BC-encoded once, ever, by anyone.

Everything below follows from that one idea.

## 2. Layers

Cook code is split one concern per translation unit. `CookPipeline` orchestrates
and owns no mechanism.

| unit | concern |
|---|---|
| `assetlib/cooker.h` | The **cooker contract**: `CookContext` / `CookResult` / `ICooker`. No pipeline dependency — cooker implementations and `engine_cook_worker` include only this. |
| `modules/assetlib/src/cook/key.{h,cpp}` | **Identity + staleness.** Builds the DDC key; `cookIsStale()` is the entire "is the cooked output already correct?" policy. |
| `cook/dispatch.{h,cpp}`, `cook/worker_posix.cpp`, `cook/worker_win32.cpp`, `cook/result_file.cpp` (under `modules/assetlib/src/`) | **Execution mode.** Isolated child process vs in-process behind an exception net. `dispatchCook()` is the seam every cook passes through — and the hook for remote/farm execution. |
| `assetlib/ddc.h`, `ddc/{hash,store,gc,fs_util}.cpp` | **The store.** Two-tier content-addressed blobs; `hash.cpp` is the one function composing a key. |
| `assetlib/ddc_manifest.h`, `ddc/manifest.cpp` | **Cached-output record format.** A cook's output set as a manifest of per-member content-hashed blobs. |
| `assetlib/task_graph.{h,cpp}` | **Scheduling.** Cost-weighted DAG, memory-budget admission, thermal governance. |
| `cook/pipeline.cpp`, `cook/pipeline_batch.cpp` | **Orchestration** only: what to cook, in what order, what the registry records after. |
| `cook/env.h` | The `COOK_*` env-knob reader. |
| `src/assets/cookers/` (engine) | The concrete cookers (`MeshCooker`, `TextureCooker`, `ShaderCooker`, `MaterialCooker`, `SceneCooker`, and the clip cooker `MeshCooker` routes to) and `CookService`, the editor/CLI driver. The scene cook expands prefab instances (`src/assets/prefab.h`), and a scene is stale when a prefab it places is newer than its cook. |
| `src/assets/import/` (engine) | The import format and its front ends: what a model file IS before a cooker emits it. §2.1. |

`modules/assetlib/info.md`'s source-layout table is the file-by-file map.

### 2.1 The import side: every model file becomes an ImportedScene (WO-009..016)

A cooker used to parse its own input, one code path per library: glTF through
cgltf in one function, static and skinned FBX through two Assimp setups, clips
through a third inside the running editor. Every format's quirks reached
cooking code, and a new format meant another copy.

Now a model file is read by exactly one **front end** into the engine's own
import format, `ImportedScene` (`src/assets/import/imported_scene.h`: nodes,
meshes, materials, a skeleton, clips, and a `dropped` list), and ONE back end
cooks it:

```
  .gltf/.glb ──[CgltfFrontend]──┐                      ┌─[meshcook back end]──> cooked mesh (v2 static, v7 skinned)
                                ├──> ImportedScene ────┤
  .fbx/.obj/.dae/… ─[Assimp]───┘    (checkScene)      └─[clip cooker]────────> cooked clip (clips, no triangles)
```

- **The format depends on the standard library alone** (audit LAYER-05), so no
  parser's types reach the back end, and Assimp stays inside its front end
  (IMP-01).
- **Every loss is reported**, as data: `Dropped` with an effect. `Wrong` (the
  asset is incorrect without it: a required extension, a skin the format
  cannot carry) refuses the cook; `Less` (morphs, vertex colours, extra UV
  sets, cubic-spline tangents) is logged and cooked around.
- **A contract suite** (`tests/import_contract.h`) holds every front end to
  the same reference scenes, compared by meaning, not bytes.
- **Hostile input is fuzzed** (`fuzz_import_frontend_test`), and depth is
  treated as input: no front end recurses on the node tree (WO-039).
- **An animation-only file cooks to a clip**, skeleton-independent (keys by
  bone name), which `ClipLibrary` binds to a character at load (WO-016).

The design, the decisions and what each switch changed in the output are in
`docs/plans/imported-scene.md`.

## 5. Invariants

These are load-bearing. Breaking one is usually silent.

1. **Cookers write to a temp path, never the final path.** Materialization
   hardlinks CAS blobs; an `ofstream` on a hardlinked output would truncate the
   blob for every project sharing it. Blobs are also stored read-only (0444) for
   the same reason.
2. **The key recipe is versioned** (`"engine-ddc-v1"`). Any change to how keys
   are built invalidates every cache everywhere — treat it as a deliberate,
   announced event.
3. **Registry writes happen only on the drain lane.** One writer connection,
   many readers (WAL). Worker-side code (e.g. scene tasks) opens its own read
   connection.
4. **Cancelled ≠ failed.** A cancelled cook must record **nothing**. Writing
   `Failed` would stamp the record with the *current* key, and staleness reads
   "same key + Failed" as "already attempted" — the asset would never cook again
   until its source changed. `CookResult::cancelled` exists for exactly this.
5. **Determinism.** Same inputs must yield byte-identical outputs, or a shared
   cache serves subtly different content to different machines. Pin compressor
   versions; no time, thread order, or iteration-order nondeterminism in output.
6. **`CookContext` is single-threaded by contract.** `addDependency` /
   `addOutput` append to plain vectors owned by one scheduling task. A cooker
   that parallelizes its *own* work must funnel these back to its `cook()`
   thread.
7. **The regression test for any cook change is a warm pass that recooks
   nothing.** Since staleness is purely key comparison, zero recooks on an
   already-cooked workspace proves every key is byte-identical. This is how the
   monolith decomposition was verified; repeat it after any future cook
   refactor. Unit coverage: `tests/cook_infra_test.cpp`, `tests/cooker_test.cpp`.

## 7. Environment knobs

| variable | effect |
|---|---|
| `ENGINE_DDC` | Local DDC root (default `~/.engine/ddc`). |
| `ENGINE_DDC_SHARED` | Shared DDC root. Unset = local only. |
| `COOK_THREADS` | Worker count (default cores − 2). |
| `COOK_MEM_BUDGET_MB` | Admission budget (default 60% RAM). |
| `COOK_TASK_MEM_CAP_MB` | Hard per-child cap (default 2× estimate, ≥ 1 GB). None in an ASan, TSan or MSan build: the sanitizer's shadow does not fit under it on Linux (BUG-0321). |
| `COOK_TASK_TIMEOUT_SEC` | Per-task kill deadline (default 3600). |
| `COOK_INPROC=1` | Force in-process cooking (no crash isolation). |
| `COOK_TEX_HQ=1` | BC7 final-bake quality. Part of the cache key. |
| `COOK_TEX_TARGET` | `bc` (default), `astc` or `etc2`. Keys textures and meshes; an unknown value fails them, by name. |
| `COOK_WORKER_TEST_CRASH` / `_HANG` | Fault injection, matched on source filename. |

## 8. Memory estimates against real cooks (WO-117)

The mesh cooker's `estimatePeakBytes` is the default, source size × 10 +
16 MB. Measured 2026-12-04 on 200 meshes (`assets/`, assimp, ozz and bgfx test
models; 150 cooked), release worker, peak memory less its own 9.5 MB:

| meshes | heap against estimate |
|---|---|
| 144 of 150 | at or under it; median 0.18 (the estimate is about 5× high) |
| 3, sources of 0.8 to 28 MB | 1.07 to 1.33× over |
| 3 with 4K textures in separate files | 5 to 12× over: a 2.7 KB `.gltf` used 187 MB |

Only the mesh file is counted, not the textures beside it that the same cook
decodes (a 4K image is 64 MB). So such meshes run as many at once as there are
workers: 10 is about 1.9 GB where 160 MB was admitted. None is killed (the cap
is at least 1 GB). Counting the images a mesh names would close the gap.


## 9. Every machine cooks the same bytes (WO-118)

Each full-matrix CI leg cooks one corpus (`scripts/cook_digest.py`); `cook-compare` fails on any file that differs. All six legs agreed since d9353b4, until the corpus's scene first named a mesh (WO-157).

| cause | fix |
|---|---|
| Sibling textures named by the asset's uuid, stored in the mesh | Named by the texture's bytes (mesh cooker v25); one already there is used, never written over (v26, BUG-0200) |
| FMA fusing where the CPU has it (arm64) | `-ffp-contract=off` ([DR-0043](../process/decisions/DR-0043-the-build-does-not-fuse-multiply-add.md)) |
| Optimized, `sin`+`cos` become Apple's `__sincosf_stret` (differs in the last bit); assimp at -O0 cooked FBX clips differently | assimp optimized in every configuration (no flag stops the merge) |
| The cooked header held the asset's uuid, given to an in-process cook and not to a worker | Always zero (mesh cooker v27, BUG-0202) |
| Assimp's unqualified `sqrt(float)` is double under libstdc++ only | assimp's C++ gets `<math.h>` first (BUG-0203) |
| A cooked scene names each mesh's `meshs/<uuid>.cooked`, and every registry minted random uuids (differed even between two cooks on one machine) | A new asset's uuid is derived from its project-relative path (scanner, WO-157) |
| `sin`, `pow` and the rest come from each platform's libm, none correctly rounded (Apple's `sinf` is off on 1.4% of inputs) | CORE-MATH, correctly rounded, replaces them in every program ([DR-0044](../process/decisions/DR-0044-sin-and-pow-are-correctly-rounded.md)) |

**Shaders** differ by platform on purpose: the key names the profiles the host
compiles and the pinned slangc's version (WO-146, WO-147). The
digest leaves them out.
