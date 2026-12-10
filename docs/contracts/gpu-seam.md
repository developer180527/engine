---
status: as-built
contract: gpu-seam
kind: functions
state: provisional
owner: src/render
header: src/render/gpu.h
implementations:
  - real: src/render/gpu_bgfx.cpp
  - real: src/render/wgpu/wgpu_gpu.cpp
  - null: src/render/gpu.cpp
tests:
  - tests/gpu_seam_test.cpp
covers:
  - src/render/gpu.h
verified: 2026-12-10
---

# gpu-seam — the renderer's own GPU vocabulary

Free functions over opaque handles (`gpu::TextureHandle`, `gpu::ColourSpace`, …)
so render code outside the bgfx backend names no bgfx type. `gpu.cpp`
dispatches each call to the backend the running renderer installed
(`render/gpu_backend.h`, WO-146): bgfx's (`gpu_bgfx.cpp`) or wgpu's
(`wgpu/wgpu_gpu.cpp`). With none installed (a server build, a cook worker,
most tests, a renderer that is down) it answers headless itself, so the
server links `gpu.cpp` and no backend. `check_gpu_seam.py` gates new bgfx
includes outside the seam.

## Nothing
Not yet written.

## Ownership
A handle is its backend's while that backend is installed; after, destroying it is a no-op. A blob is consumed by its
create (gpu.h); `adopt` stages the caller's bytes uncopied, and the engine stages just before a create, so none strands.

## Threading
Staging and `textureFormatSupported` from any thread (the backend is read atomically); creation and destruction on main.

## Timing
Not yet written.

## Errors
A cooked texture's payload must be exactly what `createTexture2D` will read:
`textureSizeMatches(w, h, mips, format, bytes)` says so, and callers ask it next
to `textureFormatSupported()`, before staging. bgfx computes the size of the mip
chain itself, so a truncated .ctex trapped a debug bgfx and was read past by a
release one (BUG-0118).

A vertex buffer's format is the cooked mesh's vertex flags
(`createVertexBuffer(blob, flags)`, WO-146), checked where the bytes were read
(`assetlib::loadMesh` refuses flags that do not describe the stride), not
here: refusing at create would strand the blob.
