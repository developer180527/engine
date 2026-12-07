---
status: plan
id: WO-128
title: Content read through one mount, writes only in the user folder, cooked content in packs
program: portability
priority: P2
size: L
state: done
depends: []
touches:
  - src/runtime/
  - src/tools/engine_player.cpp
  - src/tools/packaging/
done: 2026-12-07
evidence: pack_test, content_mount_test, fuzz_pack_test_regress; the Last Rotor runs from its packs
source: owner 2026-12-07; docs/architecture/build-pipeline.md §6
---
## Why
The player finds its project from the working folder, and a game opened from Finder starts in `/`. Nothing gives the game a place to write: a signed bundle and Program Files are read-only. And a shipped game is thousands of loose files, slow to open, easy to edit, impossible to patch by difference, and not what Android's asset packs can map.

## Done when
- [x] every runtime read goes through one mount: loose `.cache/` in development, packs in a shipped game; the content root is found from the executable (the bundle's `Resources` on Apple platforms), never the working folder
- [x] a user folder per platform (the profile's `userDir`) for saves, settings, logs and caches (`engGetUserDataDir`, `eng.getUserDataDir()`); `engine_build`'s `bundle-unchanged-after-run` runs the packaged game and finds its package byte-identical afterwards
- [x] a pack format (`docs/contracts/pack-format.md`): a table of contents (path, offset, size, hash, compression), blobs aligned for mapping, zstd per entry, stored raw when that is not 1/32 smaller; fuzzed like the other cooked formats (`fuzz_pack_test`)
- [x] one shared pack and one per level, from the scenes' references; an asset two levels use goes to the shared pack
- [x] two builds of one project give byte-identical packs (`pack_test`)

## Contract
A development build reads loose files as today.

## Not in scope
Streaming a level's pack in while playing; patch delivery.
