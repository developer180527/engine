# Third-party patches

Local fixes to vendored dependencies. Submodules pin upstream commits, so an
edit made directly in `third_party/<dep>/` lives only in one working tree and
silently disappears on a fresh clone — including in CI. Patches here are
applied on every checkout, so the fix travels with the repo.

## Naming

    <submodule-dir>__<short-description>.patch

The part before `__` is the directory under `third_party/`, which is how CI
knows where to apply it. `bgfx__shaderc-shader-language-defines.patch` applies
inside `third_party/bgfx`. A `+` in that part stands for `/`, for a submodule
nested inside another one.

## Applying

CI does this automatically (`.github/workflows/ci.yml`). By hand:

    ./scripts/apply_third_party_patches.sh

or one patch:

    git -C third_party/bgfx apply --3way \
        "$(pwd)/third_party/patches/bgfx__shaderc-shader-language-defines.patch"

Patches must be applied from inside the submodule: their paths are relative to
that repo's root, and `--3way` needs its object store to resolve context.

## Adding one

Make the change in the submodule, then capture it:

    git -C third_party/<dep> diff <file> > third_party/patches/<dep>__<what>.patch

Verify it exactly describes your working tree:

    git -C third_party/<dep> apply --check --reverse \
        "$(pwd)/third_party/patches/<dep>__<what>.patch"

## Removing one

Every patch here is a divergence from upstream and a maintenance cost — it can
conflict whenever the submodule is bumped. Prefer upstreaming the fix, then
delete the patch once a release contains it.

## Pinning policy

- **Pin a submodule to a tagged release** wherever upstream tags them. A tag is
  a version someone else has tested and named, and its release notes are what
  the review below reads. Pin to an untagged commit only for a fix no release
  has yet, and say which fix in the bump's commit message.
- **Where upstream doesn't tag,** pin the commit and note the date. stb, tlsf and
  recastnavigation have no current tags. bgfx, bx and bimg are pinned by
  bgfx.cmake's tag, which names their commits.
- **Each quarter, review every pin** against upstream's release notes since it.
  Take security and bug fixes through a work order like WO-101: one commit per
  library, each patch here re-checked (re-applied, or deleted because upstream
  has it), and the sanitizer lanes run with CI's options.
- **Leave the vendored copy alone.** An edit goes in a patch here, never only
  in the submodule.

## Current patches

- **`bgfx__shaderc-shader-language-defines.patch`** — when shaderc runs on
  macOS (`--platform osx`) for a non-Metal profile, it did not define
  `BGFX_SHADER_LANGUAGE_SPIRV` / `_WGSL` / `_HLSL` / `_DXIL`, so a shader took
  the wrong preprocessor branch and glslang tried to parse bgfx's dialect as
  HLSL: *"(75): error at column 19, HLSL parsing failed"*. Every SPIR-V shader
  built on a Mac fails without it. Upstream has since fixed the Linux, Windows
  and Android branches, but not this one (re-checked at bgfx 9714e32, WO-101
  stage 5). Worth upstreaming.

- **`bgfx__shaderc-hlsl-interface-newer-sdk.patch`** — on Windows SDK
  10.0.26100, `COM_NO_WINDOWS_H` no longer supplies COM's macro set
  (`interface`, `STDMETHOD`, `PURE`, ...) that the D3D shader headers use, and
  shaderc_hlsl.cpp failed with hundreds of errors inside SDK headers. On MSVC
  the patch lets `<objbase.h>` in, as other D3D consumers do; the
  Linux/macOS path keeps its d3d4linux shims. Windows-only, so CI's Windows job
  is its test. Still needed at bgfx 9714e32.

- **`bgfx.cmake__no-dxil-on-arm64-windows.patch`** — `bgfx_compile_shaders`
  builds `s_6_0` (DXIL) on every Windows host, but shaderc makes DXIL by loading
  bgfx's `dxcompiler.dll`, which is x86-64 only, so on Windows-on-ARM every
  shader failed (*"Unable to load DXC compiler"*). The patch skips the profile
  on ARM64 hosts. Re-made for bgfx.cmake v1.172, where the profile list moved
  inside `if(NOT ARGS_PROFILES)`.

- **`bgfx__mtl-timer-query-race.patch`** — bgfx's Metal GPU timer
  (`TimerQueryMtl`) fills its results from a command buffer's completed
  handler, which runs on a Metal thread, while the render thread reads them in
  `get()` and calls `resolve()` from that same handler. At bgfx 9714e32 that
  raced in four places (handler stores against `get()`, `resolve()` against
  `shutdown()` and `beginFrame()`). The patch makes the handler publish only
  atomics (`m_begin`/`m_end`/`m_frameNum` and a per-sampling `m_completed`
  flag), moves `resolve()` to `beginFrame()` on the render thread, and, under
  TSan only, adds `__tsan_release`/`__tsan_acquire` around handler
  registration: Metal orders "handler added" before "handler runs", but TSan
  can't see that. The closure captures `self = this` rather than `this`, because
  clang reads a captured `this` before the handler body's first statement, so
  that read would come before the acquire. Pinned by `eng_window_test` under
  TSan, which reports the races if the patch is reversed (4 of 6 runs) and is
  clean with it (30 of 30). Rewritten for bgfx.cmake v1.172; the earlier
  version only fenced the old timer. Worth upstreaming.

- **`bgfx__mtl-transient-upload-ring.patch`** — bgfx's Metal backend
  uploaded each frame's transient vertex and index buffers with
  `BufferMtl::update`, which makes a new `MTLBuffer` (`newBufferWithBytes`)
  and blits from it: an allocation and a blit pass every frame, 4 % of The
  Last Rotor's play CPU (Instruments, 2026-12-06). The patch gives each
  transient buffer one copy per frame in flight, in shared memory; the CPU
  writes this frame's copy and binds it. A copy is reused only after submit's
  `m_cmd.finish()` has waited for the frame that last read it, the guarantee
  the scratch buffers already rely on. No allocation and no blit pass a frame.
  Worth upstreaming.

- **`bgfx__mtl-present-in-frame-command-buffer.patch`** — `flip()` made a
  second command buffer every frame only to present the drawable, so a frame
  committed two. The frame's own command buffer now presents before it is
  committed, and `flip()` finds nothing left. The engine sets
  `BGFX_RESET_FLIP_AFTER_RENDER`, so this presents at the same point. Worth
  upstreaming.

- **`bx__radix-sort-small-insertion.patch`** — `bx::radixSort` clears and
  prefix-sums a 2048-entry histogram on every pass (six for 64-bit keys)
  whatever the size, and bgfx sorts each frame's draws with it: for The Last
  Rotor's 23 draws, 0.14 % of a core, nearly all histogram. Up to 64 keys the
  patch sorts by insertion in place. Both are stable, so the order is the
  same (checked against `std::stable_sort` for every size up to 200, with
  heavy duplication). Worth upstreaming.

- **`assimp__obj-float-parse-exact.patch`** — assimp 6.0.6's OBJ parser
  (`ObjFileParser::parseFloatDirect`, from the string_view rewrite, #6974)
  summed a number's fraction in float, digit by digit, so it rounded at every
  digit: over the 362 993 numbers in the repository's OBJ files, 38% read up to
  3 ulp away from the correctly rounded float, where the `fast_atof` it
  replaced was off on 2.3%, by 1 ulp. The patch reads the digits as one exact
  integer and scales once in double (exact up to 19 digits and 10^±22), which
  matches `strtof` on every one of those numbers and on 2 million random ones,
  and keeps upstream's fixes for `1e-39` and `0e400`. Pinned by
  `frontend_assimp_test` (2c). Worth upstreaming (WO-101 stage 2).

- **`ozz-animation__no-asserts-on-untrusted-archive-input.patch`** — ozz's
  `IArchive` trusts its input ("reading cannot fail"): each read asserts, in
  debug only, that it got all its bytes. The engine feeds it archives off disk,
  so a short one aborted a debug build inside `ar >> x`, before
  `anim::GuardedStream` could refuse it, and a release build went on with
  uninitialised memory (BUG-0045). The patch removes the READ-side asserts (the
  type tag, every primitive read, every array read) and keeps the write-side
  ones, since a short write of our own bytes is a real defect. It also
  value-initialises each primitive before reading it. Without that, a short
  read of a count left it indeterminate, and ozz allocated from it before the
  engine's check ran: an assert in debug, an allocation sized by stack garbage
  in release (BUG-0106). Short array reads (`LoadBinary`) are zero-filled the
  same way. And `Skeleton::Load` refuses fewer name chars than joints and
  bounds its name walk: a cut inside the char count read as 0, and its strlen
  loop ran off the allocation (found by the same test under ASan). A joint the
  walk runs out of names for names the buffer's final NUL, never one past it:
  the chars end the allocation, so that pointer was past it (BUG-0112). And an
  empty array is not loaded at all: the key types' loaders form `_keys->values`
  from a null pointer when the count is 0, which UBSan reports (found by CI,
  whose UBSan halts on the first report). Pinned by
  `cooked_skin_truncation_test`, which cuts a skeleton and a clip archive at every length, re-signs each so the mesh v6 digest matches,
  and requires every one to be refused. Without the primitive hunk it aborts
  among the skeleton cuts; without the value-initialisation, on the clip cut
  at 22 bytes; without the skeleton.cc hunk, ASan reports a heap overflow in
  `Skeleton::Load`. Its last section is a whole archive whose names have fewer
  NULs than joints; without the last-joint bound it fails, and ASan reports the
  over-read in `decodeCookedSkeleton`.

Removed at bgfx.cmake v1.172 (WO-101 stage 5), because upstream now has each
fix: `bgfx.cmake__shaderc-optimization-genex` (the `$<IF:...>` comma),
`bx__shift-amount-in-range` (bx rewrote its half-float conversion and masks
variable shift amounts; checked under UBSan over 44 million floats and all
65 536 halves, bit-identical to the patched old bx), `bx__arm64-msvc-arch-detection`
(bx now recognises `_M_ARM64` and gates SSE on `BX_CPU_X86`), and
`bgfx__mtl-null-pointers` (bgfx checks the vertex attribute list and creates
the render encoder before using it at the end of `submit()`). Also removed,
because it was not needed: `bgfx.cmake__bimg-encode-missing-astcenc`. Core
`bimg` already compiles astc-encoder, and `engine_cooking` links it after
`bimg_encode`, so the encoder resolves without a second copy; ASTC cooks
(`texture_format_test`) encode byte-identically twice without the patch.
