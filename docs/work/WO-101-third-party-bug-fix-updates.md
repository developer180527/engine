---
status: plan
id: WO-101
title: Take the upstream bug fixes our third-party pins are missing, in risk order
program: process
priority: P1
size: L
state: active
depends: []
touches:
  - third_party/miniaudio/miniaudio.h
  - third_party/lua/src/lua.h
  - third_party/patches/README.md
  - .gitmodules
  - CMakeLists.txt
source: dependency review 2026-12-01 (upstream release notes and commits since each pin, read through the GitHub API)
---
## Why
Every pin was checked against upstream on 2026-12-01. Most are 6 to 25 months behind, and the releases since are mostly fixes, several in code this engine runs every frame or on untrusted input:

- **Jolt** (v5.2.0, Nov 2024 → v5.7.0). 5.7.0 fixes a race in `JobSystemWithBarrier` where `WaitForJobs` could return early, "resulting in memory corruption and a hang". `src/physics/jolt_jobs_adapter.h` subclasses exactly that class. The same release fixes `Semaphore::Acquire` ignoring `EINTR`. Since our pin there are also fixes to `CharacterVirtual` (we use it: stuck characters, a crash when a hit body is removed, speed-up along walls), restitution adding energy, contact-remove callbacks firing on a zero time step, deterministic-build differences between macOS and Linux (our determinism gate), and broad-phase stack overflows at high body counts. 5.3 to 5.7 have small API changes (`Docs/APIChanges.md`), and `PhysicsSettings::mDeterministicSimulation` is removed.
- **Assimp** (May 2026 master → v6.0.6). Four CVEs (CVE-2025-70069 to 70072) and dozens of heap overflows, out-of-bounds reads and null dereferences, several in importers we build (FBX, Collada, PLY, OBJ). Imports run in the isolated `engine_cook_worker`, which limits the damage, but untrusted files go through it. We carry `assimp__no-zi-debug-info.patch`.
- **flecs** (4.1.5+, May 2026 → 4.1.6). About 130 bug fixes: deferred command batching, `on_replace`/`on_remove` hook ordering, observers seeing dead entities during cleanup, world-teardown asserts. This engine leans on all of these (the palette release hook, the contact stream). **4.2.0 is not a fix release:** it removes implicit defer mode and several APIs, and needs its own order.
- **miniaudio** (0.11.25 → 0.11.26). Almost entirely fixes: the ends of sounds cut off, races in the resource manager that touch freed memory during async load and teardown, a volume-change race during playback, a crash on null decoder callbacks.
- **stb_image** (Apr 2026 → Nov 2026). A run of hardening: BMP dimension and height checks, GIF code-size limits, no success reported for an empty image. We decode untrusted textures with it.
- **Lua** (5.4.7 → 5.4.9). Garbage-collector memory-safety fixes (the emergency GC collecting a `__newindex` metatable in use; a new metatable on an all-weak table fooling the GC). Same ABI. 5.5 is a language change: not here.
- **bgfx / bx / bimg** (Apr 2026 → bgfx.cmake v1.172). Metal: an index-buffer update overrun, buffers leaked at shutdown, a wrong scissor after a window resize. D3D12: scratch descriptor heap overflow. Device-lost handling. bimg: 32-bit size overflows with large images, bounds checks. bx: DLL search-order hijacking in `dlopen`, and fixes from adding ASan/UBSan to its CI. We carry 8 patches against these, and each must be re-checked against upstream.
- **Dear ImGui docking + ImGuizmo** (Apr 2026 → v1.93.1 / ImGuizmo 1.10). Editor only. ImGui 1.92.8 swapped `AddRect`/`AddPolyline` arguments, and ImGuizmo's fixes for that land alongside its own (disappearing axis, jitter, multi-view). The two move together.
- **GLFW** (3.4+ master → 3.5.1, 14 commits). Cocoa key events not emitted, Win32 media-key scancodes, Wayland fixes. Small and low-risk.
- **nlohmann/json** (3.11.3 → 3.12.0). Edge cases only (a null `FILE*` crash, locale-dependent SAX floats). Low value, and the scene fixtures pin our output byte for byte.
- **ozz-animation** (0.16.0 → 0.17.0). NaN fixes in two-bone IK and the cross product. We carry `ozz-animation__no-asserts-on-untrusted-archive-input.patch`.

Nothing to take: cgltf, recastnavigation and tlsf are level with upstream. SQLite (3.53.4) is the last patch of its line, and 3.54 is a feature release.

## Done when
- [x] **Stage 1, drop-in, fixes only:** miniaudio 0.11.26, stb_image (latest, with stb_image_write), Lua 5.4.9. Full ctest, plus the audio tests and the texture-cook fuzzers, green. (2026-12-01: see the log)
- [x] **Stage 2, untrusted input:** assimp v6.0.6, its patch re-applied or dropped as upstreamed. The import contract suite and `frontend_assimp_test` are green, and FBX/Collada/OBJ/PLY cook the same bytes as before or differ only where a fix explains it. (2026-12-02: see the log)
- [x] **Stage 3, the ECS:** flecs 4.1.6 (not 4.2.0). Full ctest under the thread sanitizer, and the editor's play/stop cycle without leaked palette slots. (2026-12-02: see the log)
- [x] **Stage 4, physics:** Jolt v5.7.0, through `APIChanges.md` 5.3 to 5.7. The determinism gate is re-baselined only with a stated reason. Character controller and contact-stream tests are green. (2026-12-02: see the log)
- [x] **Stage 5, renderer:** bgfx.cmake v1.172. Each of the 8 patches is re-applied, or deleted because upstream has it (say which). The renderer conformance suite and the sanitizer jobs, including the Metal UBSan run that motivated `mtl-null-pointers`, are green. (2026-12-02: see the log)
- [x] **Stage 6, editor and the rest:** ImGui + ImGuizmo together, GLFW 3.5.1, nlohmann 3.12.0, ozz 0.17.0 (after WO-053), each with its own patch re-checked. (2026-12-02: see the log)
- [x] Each stage is its own commit, so a regression can be bisected to one library. (Stages 5 and 6 went further: one commit per library, with fixes as separate commits.)
- [x] A short policy in `third_party/patches/README.md` (or beside it): pin to tagged releases where upstream has them, and review pins against upstream release notes each quarter. (2026-12-02: "Pinning policy")

## Not in scope
- flecs 4.2.0 (breaking: implicit defer removed) and Lua 5.5. Each needs its own order if wanted.
- New features from any of these.

## Log
- 2026-12-01 — **Stage 1 done: miniaudio 0.11.26, stb at 6b5799b, Lua 5.4.9.**
  - **Nothing local lost.** The vendored copies were identical to their upstream
    releases before the update (`third_party/lua/src` to 5.4.7's, `miniaudio.h`
    byte for byte to 0.11.25's), and none of the three carries a patch. Lua's
    tarball matched the SHA-256 lua.org publishes.
  - **No API change the engine sees.** Lua's `lua.h` differs only in its version
    and copyright lines, `luaconf.h` not at all, and the source list is the same.
    miniaudio's 1 124 `MA_API` declarations are identical. The engine uses only
    `stb_image.h` (PNG, JPEG, TGA; `stbi_load` with 4 channels, valid under the
    new entry check), none of the headers stb moved to `deprecated/`.
  - **Same pixels.** All 215 PNG, JPEG and TGA files in the repository decode to
    identical bytes with the old and new stb (FNV-1a over the decoded RGBA), so
    no cooked texture changes.
  - **Tests.** All 198 tests of every lane (unit, stress, soak, fuzz regress and
    explore, determinism, asset, perf, docs, audit) pass; the build is free of
    warnings under -Werror. Under ASan+UBSan: audio_provider_asan, eng_play_test,
    script_host_test, the texture and cooker tests, cook_hardening_test and both
    fuzz_import_frontend runs pass.
  - **What it fixed, seen here.** A mutation fuzz of stb_image as the engine
    configures it (seeds: the repository's images; ASan+UBSan) stopped the OLD
    stb within minutes on a signed overflow in its JPEG IDCT
    (stb_image.h:2502 at 31c1ad3); the new one decodes that file cleanly,
    and ran about 25 minutes over the same seeds with no report before it was
    stopped. A bounded equal run (115 small seeds, mostly PNG, 300 mutations
    each) was clean for both.
  - **Not run:** Lua's own 5.4.9 test suite under ASan (blocked in this
    session: it executes the downloaded test scripts). Worth running by hand:
    build `third_party/lua/src` with `-fsanitize=address,undefined` and run
    `lua -e"_U=true" all.lua` in the extracted lua-5.4.9-tests.
- 2026-12-02 — **Stage 2 done: assimp v6.0.6, with one new patch.**
  - **From where.** The pin was v6.0.5 and 3 commits, not May's master; v6.0.6
    is 198 commits on top of it, none lost. `assimp__no-zi-debug-info.patch`
    still applies (upstream still adds /Zi).
  - **A new warning, kept out.** 6.0.6 turns Clang's `-Wunsafe-buffer-usage` on
    for its own sources: 4 187 warnings a build, all inside assimp. The engine
    turns it off for the assimp target (CMakeLists.txt), and the build is back
    to none.
  - **An accuracy regression, found and patched.** `import_digest` (new,
    `tests/import_digest.cpp`: what a front end makes of a file, hashed part
    by part) over the repository's 373 FBX and OBJ files, before and after:
    every FBX identical, every OBJ's meshes changed. The cause is the OBJ
    parser's new `parseFloatDirect` (#6974), which sums the fraction in float:
    of the 362 993 numbers in those OBJ files it reads 38% wrongly, by up to
    3 ulp, where the old `fast_atof` was off on 2.3% by 1 ulp. That is not a fix
    a cook may differ by. `assimp__obj-float-parse-exact.patch` reads the digits
    as one exact integer and scales once in double: exact against `strtof` on
    all of those numbers and on 2 million random ones, with upstream's
    `1e-39` and `0e400` fixes kept.
  - **What the cooks see now.** With the patch, 278 of the 373 files import
    exactly as before (all 197 FBX, 81 OBJ). The other 95 are OBJ files, and
    they are exactly the 95 in which `fast_atof` misread a number: they now
    hold the correctly rounded value, which is the only change.
  - **Pinned.** `frontend_assimp_test` 2c imports an OBJ whose coordinates
    6.0.6 misreads by 2 to 3 ulp, and checks them against `strtof`.
  - **Tests.** All 198 tests of every lane pass (the board check aside, which
    was regenerated after it ran). Under ASan+UBSan: frontend_assimp_test, the
    import contract suite, assimp_weights_test, the cook tests and both
    import fuzz runs pass, and all 373 models import with no report.
  - **Seen on the way, not this stage's:** the same FBX files import to
    slightly different animation keys in the Debug (ASan) build and the
    untyped default build: the engine compiles assimp at -O2 in Debug only, and
    Clang fuses multiply-adds there. Unchanged by the update (FBX imports
    identically before and after within each build); a cook's bytes depend on
    the build configuration that ran it.
- 2026-12-02 — **Stage 3 done: flecs 4.1.6.**
  - **From where.** The pin (1 May master) lies between v4.1.5 and v4.1.6, on
    the same line: 160 commits, nothing dropped, no local patch. No C function
    the engine calls changed its declaration or went away (43 checked), and
    the engine compiled unchanged, with no warning.
  - **It found an ABI hole (BUG-0102).** The C++ CombatKit, built that morning
    against 4.1.5's headers, LOADED into the new host and crashed inside its
    own flecs templates: the kit fingerprint did not name flecs. It does now
    (`|flecs4.1.6`), so a kit built against another flecs is refused by name.
    Every C++ kit must be rebuilt once; C kits (eng_module.h) see no flecs and
    are unaffected.
  - **And an abort at exit (BUG-0103).** The refused-kit path showed that an
    EngineRuntime destroyed without shutdown() ended in std::terminate. The
    destructor shuts the engine down now (`runtime_raii_exit_test`).
  - **Tests.** All tests of every lane pass, kit_lifecycle_test with CombatKit
    rebuilt against 4.1.6. The unit lane under ThreadSanitizer: 154 of 154, no
    report. Palette slots: `skin_palette_test` holds the play/stop mechanism
    itself (flecs fires on_remove at world teardown, so a Snapshot world's
    palettes come back) and passes on 4.1.6.
- 2026-12-02 — **Stage 4 done: Jolt v5.7.0.**
  - **From where.** v5.2.0 to v5.7.0, 631 commits on one line, no local patch.
    Of APIChanges.md 5.3 to 5.7 the engine used none of the renamed or removed
    API; Jolt stays behind EnginePhysicsProviderV1, and no kit-facing header
    includes it, so no kit needs rebuilding.
  - **Two build changes.** Jolt 5.6's GPU compute backends (DX12, Vulkan,
    Metal, CPU compute) default ON and need dxc and spirv-cross on macOS: the
    engine turns all four off. And 5.7 added `JobSystem::CreateJobs`, which
    `PhysicsSystem::Update` now uses for its per-step jobs: `JoltJobsAdapter`
    implements it as Jolt's own pool does, each job carrying the same depth
    wrapper as `CreateJob`'s (BUG-0055).
  - **`JPH_DEBUG` is now a Debug-configuration define**, not `!NDEBUG`: the
    untyped default build runs Jolt without asserts (it had them before).
    physics_conformance_test's overflow case still runs only where NDEBUG is
    defined, which is now more cautious than it needs to be, and safe.
  - **What moved.** All the physics tests pass; what they measure changed only
    where Jolt's fixes say it would. Dropped bodies bounce less (the ball's
    landings 3 to 2, the box's 4 to 3: restitution no longer adds energy); the
    2 000-box pile rests 1 cm lower (minY 0.48 to 0.47). The contact-overflow
    fix (BUG-0096) still holds: 0 of 2 048 begins twice.
  - **Faster.** Release, 2 000 bodies: 1.45 to 1.47 ms a step before, 1.28 to
    1.29 after (three runs each), about 12%.
  - **Tests.** All 199 tests of every lane pass. Under ThreadSanitizer the unit
    lane passes, 154 of 154, and stress_physics three times, with no report
    (the motivating fix is a race in JobSystemWithBarrier, which the adapter
    subclasses).
- 2026-12-02 — **Stage 5 done: bgfx.cmake v1.172.**
  - **From where.** bgfx.cmake v1.172.9657-622, which pins bgfx 9714e32,
    bx 150eb9f and bimg 38ceda5. That release no longer carries bgfx, bx and
    bimg as submodules: it fetches them at configure time (FetchContent). The
    engine never fetches during a build, so all three are now this repository's
    own submodules, at `third_party/{bgfx,bx,bimg}`. The root CMakeLists reads
    the SHAs out of bgfx.cmake's FetchContent_Declare calls and stops
    configuring if a checkout differs, so the two can't drift. Clones need
    `git submodule update --init` once.
  - **The 8 patches.** Kept: `bgfx__shaderc-shader-language-defines` (the macOS
    branch still lacks the defines) and `bgfx__shaderc-hlsl-interface-newer-sdk`
    (Windows SDK 26100; CI's Windows job tests it). Remade for the new layout:
    `bgfx.cmake__no-dxil-on-arm64-windows` (Windows-on-ARM; CI tests it) and
    `bgfx__mtl-timer-query-race` (rewritten, see below). Deleted because
    upstream fixed them: `bgfx.cmake__shaderc-optimization-genex`,
    `bx__shift-amount-in-range` (UBSan sweep over 44 million floats and all
    65 536 halves, bit-identical to the patched bx), `bx__arm64-msvc-arch-detection`,
    `bgfx__mtl-null-pointers`. Deleted because it was never needed:
    `bgfx.cmake__bimg-encode-missing-astcenc`. Details are in
    third_party/patches/README.md.
  - **API port.** bgfx raised its baseline: instancing, 2D-array and 3D
    textures are no longer caps but guaranteed (the opaque pass's no-instancing
    fallback and its warning are gone). `Init::resolution` became
    `Init::swapChain`, reset and window framebuffers take a `SwapChain`, and
    `bgfx/platform.h` is gone. The video decoder (new, default ON, links
    VideoToolbox, CoreMedia and CoreVideo) is turned off (WO-050).
  - **Shader format.** shaderc writes shader binary version 14 (raw SRV/UAV
    masks from v12; a u16 uniform count from v14), and the runtime refuses
    anything below 12, so every shader re-cooks (shaderc's mtime is in the DDC
    key). The cooker's reflector reads 12 to 14 and names any other version in
    its error instead of misreading it. OpenGL's minimum is now 4.3, so the
    `glsl` profile is `430`; shaderc no longer knows `150`.
  - **Player audit.** Core bimg's PNG/BMP writers now reference bimg's WIC stub
    `imageEncodeWic`, which the "no cook stack in the player" audit took for an
    encoder. The marker is `imageEncode(?!Wic)` now, still catching every real
    encoder.
  - **Two bugs found.** BUG-0104: the engine's allocator adapter gave bgfx
    8-byte-aligned blocks where bx 1.172 assumes 16 (ASan stopped at init).
    BUG-0105: the TSan suppression for Metal's handler copy matched any frame,
    so it had hidden every race in every handler body. bgfx 1.172's GPU timer
    had four, now fixed by the rewritten timer patch. With the patch reversed,
    the narrowed suppression lets them through (4 of 6 runs).
  - **Modules need bx's compile options (found by CI).** bx's math header now
    pulls in its SIMD layer, which on x86 uses SSE4.1 intrinsics, and bx
    publishes `-msse4.2` only to what links it. `engine::headers` (hot-reload
    modules) copies include dirs and defines, not options, so `hot_reload_game`
    failed on Linux x86 Clang: *"'__builtin_ia32_roundpd' needs target feature
    sse4.1"*. Apple's x86_64 default CPU has SSE4.1, which is why macOS never
    showed it; the error reproduces there with `-march=x86-64`. engine::headers
    and the installed SDK (`ENGINE_BUNDLED_OPTIONS` in
    EngineRuntimeDefinitions.cmake) now replay bx's public options.
  - **Debug bgfx is stricter.** In a BGFX_CONFIG_DEBUG build (the ASan tree),
    bgfx now asserts at shutdown on a `bgfx::Memory` never passed to it, and bx
    reports every block still allocated at exit. gpu_seam_test stranded a blob
    on purpose, and now hands the same blob to an RGBA8 create after checking the
    refusal, which also shows the refusal left it intact.
    texture_ownership_test and mesh_ownership_test never shut bgfx down, and the
    exit report (printed one character per NSLog call) timed them out. A
    `TestDeviceScope` in gpu_test_device.h now shuts down on every return path.
  - **The ozz patch, reconciled.** The committed
    `ozz-animation__no-asserts-on-untrusted-archive-input.patch` lacked the
    primitive-read hunk that BUG-0045 describes (it lived only in a local
    checkout) and named BUG-0044. Since mesh v6 the BUG-0045 seed no longer
    reaches ozz, so nothing noticed. New `cooked_skin_truncation_test` cuts a
    skeleton and a clip archive at every length, re-signed so the digest
    matches. Against the committed patch it aborted among the skeleton cuts.
    With the hunk, it then aborted on a 22-byte clip: a short count read left
    the count indeterminate and ozz allocated from it (BUG-0106), fixed by
    value-initialising each primitive read. The patch is regenerated from the
    checkout, and the README now has its entry.
  - **Tests.** Default build: every test of every lane passes (200), including
    texture_format_test with real ASTC encodes. ThreadSanitizer and
    ASan+UBSan unit lanes: every test passes. The ASan lane first found an
    out-of-bounds strlen in ozz `Skeleton::Load` on a truncated archive whose
    char count read as 0; fixed in a follow-up commit (BUG-0106's patch now
    covers skeleton.cc). Windows-only patches
    (hlsl-interface, no-dxil) are left to CI's Windows jobs.
- 2026-12-02 — **Stage 6, part 1: GLFW 3.5.1, nlohmann 3.12.0, ozz 0.17.0 (ImGui and ImGuizmo next).**
  - **Found first: the editor's UI drew nothing since stage 5 (BUG-0107).** Its
    ImGui shaders were checked-in binaries in shader format v11, which bgfx 1.172
    refuses. No test created the editor's ImGui program, so nothing noticed. They
    are now compiled at build time from bgfx's own sources (target
    `editor_imgui_shaders`), pinned by `editor_imgui_shaders_test`, and the
    renderer logs an error if its program fails to create. bgfx's current
    fragment shader adds an output-conversion uniform (`u_imguiOutput`); the
    renderer sets it to passthrough, matching the old shader.
  - **GLFW 3.4+99 → 3.5.1** (13 commits, no API change, no patch). On macOS,
    Ctrl+Tab, Ctrl+Esc and Cmd+Period now reach the app (ImGui's window switcher
    uses Ctrl+Tab). The real-window test ran (not skipped).
  - **nlohmann 3.11.3 → 3.12.0.** Both vendored copies were byte-identical to
    upstream 3.11.3; 3.12.0's single header is the same from the tag and the
    release asset (SHA-256 aaf127c0...). It didn't build at first:
    `cooked_scene.h` subclasses nlohmann's internal DOM builder, which gained a
    second template parameter (the input adapter, for diagnostic positions). The
    builder now names the adapter type nlohmann's own `input_adapter()` makes for
    the payload's const iterators. The scene fixtures, which pin output byte for
    byte, are unchanged, and the depth-cap fuzzer passes. No kit header reaches
    nlohmann, so its ABI namespace change touches no kit.
  - **ozz 0.16.0 → 0.17.0.** The patch applies unchanged: neither file it
    touches changed upstream. 0.17's math types now initialise themselves
    (SoaTransform and Transform to identity); layouts are the same and the kit
    surface reaches no ozz. `Cross3` changed its SSE formula; the engine calls
    neither it nor the IK jobs, and the determinism gate passed against its
    existing baseline.
  - **Tests.** Each library on its own: the full suite, 200 of 200. ozz also
    under ASan+UBSan (unit and fuzz-regress, 166 of 166) and ThreadSanitizer
    (unit, 155 of 155).
  - **Correction (CI).** The ASan+UBSan counts above, and stage 5's, were run
    without CI's `UBSAN_OPTIONS=halt_on_error=1`, and UBSan recovers by default:
    `cooked_skin_truncation_test` passed locally while printing two "member
    access within null pointer" reports from ozz's key loaders, and failed CI's
    sanitizer job. Fixed in the ozz patch (an empty array is not loaded; see
    BUG-0106), and the lanes rerun with CI's exact options.
- 2026-12-02 — **Stage 6, part 2: Dear ImGui v1.93.1-docking and ImGuizmo 1.10, together.**
  - **ImGuizmo 1.10** moved its sources to `src/`; the `imgui` target follows.
  - **The API changes the editor met:** `AddRect`'s argument order is now
    `(rounding, thickness, flags)` (two call sites: the Game View's border and
    the window chrome's outline), and `ImDrawData::CmdListsCount` is gone
    (`CmdLists.Size`). The build now defines `IMGUI_DISABLE_OBSOLETE_FUNCTIONS`,
    so a call in the old argument order fails to compile rather than drawing a
    1-pixel-rounded, 0-thick border. ImGuizmo 1.10 builds under it unchanged.
  - **One behaviour change kept as it was:** `ImGuiItemFlags_LiveEditOnInputScalar`
    now defaults off, so a typed number would apply only on Enter or focus loss.
    The inspector writes every field as it changes; with the new default, an
    edit typed and then abandoned by clicking another entity in the hierarchy
    could land on the wrong entity, or not at all. The editor pushes the flag
    on each frame (`imguiNewFrame`) and pops it before `Render`.
  - **The GLFW platform backend** (`imgui_impl_glfw.*`) is now v1.93.1-docking's,
    with the one local change reapplied (the title-glyph strip); the diff against
    upstream is that hunk alone. The renderer backend is the engine's own and
    needed only the two changes above.
  - **No ImGui or ImGuizmo patch** exists, so none to re-check.
  - **Tests.** The full suite, 201 of 201, plus ASan+UBSan (unit and fuzz-regress,
    167 of 167) and ThreadSanitizer (unit, 155 of 155), with CI's sanitizer
    options. The editor opened `projects/fps_shooter` for 300 frames with no
    ImGui assert and no shader-creation error.
  - **Correction (CI, Windows).** Both Windows legs failed to build after part 2,
    for two reasons this Mac could not show. ozz 0.17 makes its warnings errors
    through `CMAKE_COMPILE_WARNING_AS_ERROR` instead of `/WX`, which our `/WX-`
    no longer overrode, so C4324 in `blending_job.cc` stopped the arm64 build;
    the property is now turned off on ozz's targets, for every compiler. And
    bgfx's new ImGui fragment shader fails `--Werror` under DXBC (X3571, `pow`
    of a possibly negative value in its sRGB decode), which `bgfx_compile_shaders`
    always passes; the editor now builds its own copy of that shader
    (`src/editor/imgui/shaders/`), with the `pow` argument clamped at 0.
- 2026-12-03 — **Review: the ozz name-walk bound still leaked one pointer (BUG-0112).**
  The stage 2 follow-up bounded `Skeleton::Load`'s strlen walk, but after a name
  ending at the buffer's last byte it gave every remaining joint a pointer one
  past the chars, which end ozz's allocation. A whole archive with a matching
  digest reaches it (three joints named "b0xb1xb2"). The patch now names those
  joints the final NUL. `cooked_skin_truncation_test` has a section for it: red
  before in Debug, with an ASan heap-buffer-overflow in `decodeCookedSkeleton`;
  green after in Debug and ASan.
