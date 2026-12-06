---
status: reference
---
# Kit-ABI component revisions: what changed in each, and what to do

> **For kit authors.** When the engine refuses your kit with *"Built against an
> older meaning of X"*, X is listed here. Rebuilding is enough to load again;
> what you need to check before shipping is in the section for X.

Every component a kit shares with the engine (the list in
`include/engine/game_module.h`, `ENGINE_ABI_COMPONENTS`) declares
`kAbiRevision`. The loader already refused a kit whose component *layout*
changed (size or alignment). A revision covers what the layout cannot see:
the same bytes coming to mean something different (WO-051). A bump makes every
kit built before it fail to load, by name, instead of loading and quietly
doing the wrong thing.

Each component starts at revision 0. Only bumps are listed.

## Transform

### Revision 1 (BUG-0255, 2026-12-06)

`rotation` is drawn as physics always read it (right-handed Hamilton); the
renderer drew it inverted. Layout and saved numbers are unchanged. A kit that
tuned rotations by eye, or used `bx::mtxFromQuaternion`, must use `rotationMatrix`.

## RigidBody

### Revision 2 (WO-126, 2026-12-07)

`sensor` took the next padding byte (still 56 bytes): a body can be a trigger
volume that reports what enters and leaves it. A kit that wrote anything but
zero to that byte would now make a sensor, so an older kit is refused. Scenes
are still saved with revision 0; a body without `"sensor"` is not one.

### Revision 1 (WO-124, 2026-12-06)

`fitToMesh` took a padding byte and `center` was appended (44 to 56 bytes): a
body can be sized from its mesh. An older kit is refused by layout too. Scenes
are still saved with revision 0; a body without the new keys reads as before.

## CharacterController

### Revision 1 (WO-111, 2026-12-04)

`grounded` moved to its own component, `CharacterState`. The layout changed as
well, so an older kit is refused by layout too. Scenes are still saved with
revision 0: `grounded` was never in them.

**What to do.** Read `CharacterState::grounded` (in the C API,
`core.CharacterState`). Physics adds it at a character's first step, so an
entity may not have it yet.

## CollisionEvents

### Revision 1 (WO-048, 2026-09-30)

| | revision 0 | revision 1 |
|---|---|---|
| when a body has the component | only on a tick with a contact event | from its first contact, **for good** |
| a quiet tick | the component is removed | the component stays, `entered` and `exited` are **empty** |

**What breaks.** A system that treats "has `CollisionEvents`" as "something
happened this tick" now runs every tick for every body that has ever touched
anything:

```cpp
// revision 0 thinking: fires every tick under revision 1
world.each([](flecs::entity e, const CollisionEvents&) { playImpactSound(e); });
```

**What to do.** Test the lists, not the component:

```cpp
world.each([](flecs::entity e, const CollisionEvents& ce) {
    if (ce.hasEnter()) playImpactSound(e);
});
```

A query for bodies with the component no longer shrinks on quiet ticks, so a
"bodies in contact" count must count non-empty lists instead.

### Revision 2 (WO-052, 2026-12-01)

| | revision 1 | revision 2 |
|---|---|---|
| what it holds | two `std::vector<flecs::entity_t>`: `entered`, `exited` | 24 plain bytes: `tick`, `first`, `entered`, `exited` (counts) |
| where the other bodies are | in the lists | in the world's contact stream, records `first .. first + entered + exited` |
| order | enters, then exits | the stream's: by step, then other, an end before a begin within a step |
| what a record says | the other body | the other body, began or ended, and on a begin the point, the normal and the approach speed |

The layout changed as well, so a kit built against revision 1 is refused by
layout too.

**What breaks.** Anything that iterates `ce.entered` or `ce.exited`: they are
counts now. `hasEnter()` and `hasExit()` still mean what they did.

**What to do.** Read the records. A kit on the C API (`include/eng/`) uses
`engGetEntityContacts` or `engGetContacts` (`eng_physics.h`) from a
FIXED_UPDATE system, which sees each step's records once, one step late:

```c
const EngContact* r; uint32_t n;
if (engGetEntityContacts(world, self, &r, &n) == ENG_OK)
    for (uint32_t i = 0; i < n; ++i)
        if (r[i].kind == ENG_CONTACT_BEGAN) playImpactSound(self, r[i].point, r[i].speed);
```

The records are valid until the next physics step: copy what you keep. The
other body may have been destroyed since; check before using it.

## SkinnedMesh

### Revision 1 (WO-053, 2026-12-01)

| | revision 0 | revision 1 |
|---|---|---|
| bones a skeleton may have | `SkinnedMesh::kMaxBones` = 128 | `SkinnedMesh::kMaxBones` = 1 024 |
| a palette's length | always 128 matrices | the skeleton's size class: 32, 64, 128, 256, 512 or 1 024 matrices, `anim::SkinPalettePool::bonesAt(paletteSlot)` |
| `paletteSlot` | an index | a size class in the top four bits, the index below |
| `SkinnedMesh::kMatrixSize` | 128 × 16 floats | **gone** |

The layout is unchanged, so only the revision refuses an older kit. A saved
scene is unchanged too: nothing above is saved.

**What breaks.** A kit that writes or reads a palette as 128 matrices
(`kMatrixSize` floats), or sizes its own buffers by `kMaxBones`, which is now
1 024. A palette for a 20-bone skeleton holds 32 matrices, and writing 128 runs
past it into another entity's.

**What to do.** Take the length from the slot, and the skeleton's bone count
from the skeleton:

```cpp
const float* m = anim::skinPalettes().at(skin.paletteSlot);
const int held  = anim::SkinPalettePool::bonesAt(skin.paletteSlot);   // matrices in m
```

A kit that takes slots itself asks for the skeleton's size,
`anim::skinPalettes().acquire(skeleton.boneCount())`; there is no
argument-less `acquire()` any more.

## Bumping a revision (engine developers)

1. Change the component, and raise its `kAbiRevision` by one.
2. Add a section here: the before/after table, what breaks, what to do.
3. Record the header: `python3 scripts/kit_abi_headers.py --record <header> --as revision-bumped`.
   `kit_abi_headers` (ctest) fails on any edit to a kit-ABI header until it is
   recorded, and `--as comment-only` is accepted only when the code, with
   comments removed, is unchanged.
