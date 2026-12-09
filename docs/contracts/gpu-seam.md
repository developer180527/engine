---
status: as-built
contract: gpu-seam
kind: functions
state: provisional
owner: src/render
header: src/render/gpu.h
implementations:
  - real: src/render/gpu.cpp
  - null: src/render/gpu_null.cpp
tests:
  - tests/gpu_seam_test.cpp
covers:
  - src/render/gpu.h
verified: 2026-12-09
---

# gpu-seam — the renderer's own GPU vocabulary

Free functions over opaque handles (`gpu::TextureHandle`, `gpu::ColourSpace`, …)
so render code outside the bgfx backend names no bgfx type. One implementation
is linked: bgfx, or the null one for server builds. `check_gpu_seam.py` gates
new bgfx includes outside the seam.

## Nothing
Not yet written.

## Ownership
Not yet written.

## Threading
Not yet written.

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
