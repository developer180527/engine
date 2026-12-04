---
status: plan
id: WO-116
title: Fuzz the audio decoders — malformed WAV, MP3, FLAC and Vorbis through createSound
program: providers
priority: P2
size: S
state: todo
depends: []
touches:
  - src/audio/miniaudio_provider.cpp
  - src/audio/info.md
  - tests/audio_provider_asan_test.cpp
source: external review, 2026-12-04 (6.1); src/audio/info.md, what `hardened` needs
---
## Why
The miniaudio provider hands encoded bytes from the game's files (WAV, MP3, FLAC, Vorbis) to third-party decoders. They have ASan coverage and the ABI conformance suite, but no fuzz target, and audio's own `info.md` names exactly that as what keeps it at `working` and not `hardened`. Other readers of untrusted bytes in the tree (scenes, meshes, clips, takes, the DDC manifest) all have one.

## Done when
- [ ] A fuzz test over `createSound`'s encoded-bytes path, in the shape of the other `fuzz_*` tests: a seed corpus of a valid file of each format, mutated, run under ASan and UBSan in CI for a fixed count, with the conformance suite's counting allocator so a leak fails it.
- [ ] Anything it finds is fixed with a BUG and pinned, or, inside miniaudio, reported upstream and worked around.
- [ ] `src/audio/info.md` moves to `hardened` if its other requirements hold, or says what is still missing.

## Log
