---
status: reference
covers:
  - src/render/
---
# The RHI

The graphics library meant to replace bgfx under the renderer. The engine draws
with bgfx today. [phases.md](phases.md) says in what order it changes, and
DR-0012 says why it is a library of its own.

## The library's home (WO-057)

DR-0012 makes the RHI a library for more than this engine, so it lives in
[`modules/rhi/`](../../modules/rhi/info.md) as its own CMake project: it
configures alone (`cmake -S modules/rhi`), has its own C ABI header, tests,
sample and installable package, and builds in CI from a checkout with no
submodules. The engine consumes it only as an installed package, through
`find_package(rhi)` and `<rhi/rhi.h>`. `engine_audit` RHI-02 fails any include
across that line, in either direction. What exists is the shell; G2 fills it.

**It stays in this repository until one of these happens, and then it moves
to its own:**

1. **A second consumer.** Another project (vCAD, or anyone's) builds against
   it. Its releases then need their own version line, issues and CI, which a
   directory in an engine repository cannot give it.
2. **Its own release cadence.** The RHI needs to ship a version the engine is
   not ready to take, or the reverse. Two cadences in one tree are two
   histories tangled in one log.
3. **An outside contributor** who should be able to work on it without
   cloning the engine and its submodules.

Not a trigger: size, or the engine's convenience. Moving before any of these
costs a second repository's upkeep for nothing; the rules above already make
the split mechanical, because nothing on either side reaches across. When it
moves, `modules/rhi/` becomes the engine's copy of a tagged release (a
submodule, as `modules/hid` already is, or a fetched package), and RHI-02
keeps guarding the engine's side.
