---
status: plan
id: WO-116
title: Fuzz the audio decoders — malformed WAV, MP3 and FLAC through createSound
program: providers
priority: P2
size: S
state: done
done: 2026-12-04
evidence: tests/fuzz_audio_decode.cpp (corpus tests/fuzz/corpus/audio_decode/, 201 seeds, in both sanitizer jobs); tests/audio_provider_asan_test.cpp (the E_OOM leak check); BUG-0186, BUG-0187; src/audio/info.md at hardened
depends: []
touches:
  - src/audio/miniaudio_provider.cpp
  - src/audio/info.md
  - tests/audio_provider_asan_test.cpp
source: external review, 2026-12-04 (6.1); src/audio/info.md, what `hardened` needs
---
## Why
The miniaudio provider hands encoded bytes from the game's files (WAV, MP3, FLAC; not Vorbis, see the log) to third-party decoders. They have ASan coverage and the ABI conformance suite, but no fuzz target, and audio's own `info.md` names exactly that as what keeps it at `working` and not `hardened`. Other readers of untrusted bytes in the tree (scenes, meshes, clips, takes, the DDC manifest) all have one.

## Done when
- [x] A fuzz test over `createSound`'s encoded-bytes path, in the shape of the other `fuzz_*` tests: a seed corpus of a valid file of each format, mutated, run under ASan and UBSan in CI for a fixed count, with the conformance suite's counting allocator so a leak fails it.
- [x] Anything it finds is fixed with a BUG and pinned, or, inside miniaudio, reported upstream and worked around.
- [x] `src/audio/info.md` moves to `hardened` if its other requirements hold, or says what is still missing.

## Log
- 2026-12-04: done. `fuzz_audio_decode` dlopens the shipping module with the counting allocator (moved to `tests/audio_test_host.h`, shared with the ASan test). It mutates one small valid WAV, MP3 and FLAC (`tests/fuzz/audio/`, made locally with `flac` and `lame`) and calls `createSound` both ways. The first 3,000 cases found two bugs from one WAV:
  - **BUG-0186:** a 3 Hz sample rate asked for 268 MB from 9 KB. Fixed in the provider: source rates below 8 kHz are refused.
  - **BUG-0187:** when that allocation failed, `ma_decode_memory` leaked its decoder. Worked around with the provider's own decode loop, which always ends the decoder. An upstream report is drafted, not filed.

  Each fix failed first: the found seed, and a 256 KB host cap in `audio_provider_asan_test` (E_OOM, 560 bytes kept, before the fix). After: 50,000 cases plain, 20,000 under ASan/UBSan and 3,000 under TSan, all clean. Vorbis is not a decoder here: the provider never compiles `stb_vorbis` in, yet `engine_build` ships `.ogg` (BUG-0188, open, the owner's choice).
