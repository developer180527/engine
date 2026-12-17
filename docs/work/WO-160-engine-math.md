---
status: plan
id: WO-160
title: The engine's own maths — Vec3, Quat and Mat4 laid out as bx's, and bx gone from outside the renderer
program: portability
priority: P2
size: L
state: todo
transition: true
depends: [WO-099, WO-156, WO-021]
touches: [src/core, src/components, src/systems, src/animation, src/physics]
source: the owner, 2026-12-17 ("why are we using bgfx math"), after bx::mtxMul compiled scalar (skinned_bench)
---
## Why
bx, bgfx's support library, holds the engine's maths: about 312 uses in 48 files of `src/`, and `bx::Vec3`/`bx::Quaternion` inside `Transform`, `PrevTransform` and `RigidBody`, so in the kit ABI's layout hash and the world hash (WO-143). Audit RHI-01 stops new uses outside the renderer; nothing removes the old. It is not good maths either: `bx::mtxMul` reloads every input for each of 16 outputs, scalar (`paletteMul`, `animator_system.h`, replaced it 22 % faster, bit for bit).

## Done when
- [ ] `core/math`: `Vec3`, `Quat`, `Mat4` with bx's memory layout (`static_assert`ed), each operation adding in a stated order with no fused multiply-add, so results are bx's bit for bit where bx had one
- [ ] each moved file checked as `animator_system_test` checks `paletteMul`: old and new compared as bits on random inputs
- [ ] components hold the engine's types; the layout hash, saved scenes and committed takes unchanged
- [ ] RHI-01 finds nothing outside `src/render/`, and becomes an error

## Contract
Nothing: same layouts, same bits.
