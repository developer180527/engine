---
status: as-built
tier: hardened
verified: 2026-12-04
parses-external-input: true
covers:
  - src/audio/
tests:
  - tests/audio_provider_asan_test.cpp
  - tests/fuzz_audio_decode.cpp
  - tests/audio_conformance/tests/conformance.rs
---
# src/audio — the engine's side of the audio provider boundary

Two files, and they are two different jobs:

| file | job |
|---|---|
| `audio_host_services.h` | the ENGINE's half — hands a provider the allocators, the job pool and the clock through `EngineAudioHostServices` |
| `miniaudio_provider.cpp` | the first PROVIDER — miniaudio behind `EngineAudioProviderV1`, built both statically and as a standalone `.so` |

The design rationale lives in the file headers and in
[`docs/guides/audio-provider.md`](../../docs/guides/audio-provider.md); this
document is the subsystem's contract with `engine_doctor` and the place its
defect history is summarised.

## Tier: `hardened`

| lane | what it holds |
|---|---|
| `audio_abi_conformance` (Rust) | dlopens the provider `.so` and holds it to the ABI: struct hash matches the C header, the reference and native providers both conform, and the native one **actually produces audio** rather than merely returning success |
| `audio_provider_asan` | the provider's allocator under ASan (BUG-0022), and a decode the host cannot give memory to returning `E_OOM` with nothing kept (BUG-0187) |
| `audio_abi_check` | the frozen-layout assertions compile and hold |
| `fuzz_audio_decode` | mutated WAV, MP3 and FLAC through `createSound`, both the full decode and the stream path, against the shipping module with a counting allocator: no crash, no sanitizer report, nothing kept, no allocation above 256 MB. The corpus runs in both sanitizer jobs on every push (WO-116) |

`createSound` takes a game's encoded bytes, and miniaudio's decoders parse them:
dr_wav, dr_mp3 and dr_flac. **Not Vorbis.** miniaudio decodes Vorbis only when
`stb_vorbis` is compiled in, and this provider does not compile it in, so an
`.ogg` file is `E_BAD_DATA` (BUG-0188).

Two rules the provider adds to miniaudio's, both from the fuzzer:

- **A source rate below 8 kHz is `E_BAD_DATA`.** Every sound is resampled to the
  device's rate, and a WAV whose header said 3 Hz asked for 268 MB from 9 KB
  (BUG-0186). At 8 kHz a sound's frames grow 6 times at most, at 48 kHz.
- **The full decode is the provider's own loop**, not `ma_decode_memory`, which
  leaks its decoder when its buffer cannot grow (BUG-0187). Worth reporting
  upstream.

## The property that must not rot

`miniaudio_provider.cpp` includes **exactly two things**: miniaudio and the ABI
header. No engine symbol, no engine header. That is what makes it a provider a
third party could have written rather than more engine wearing a provider's name,
and it is enforced structurally — the `engine_audio_miniaudio_module` target links
against nothing, so a stray engine include fails the link rather than passing
review.

Both builds come from one source, so the conformance suite tests the code the game
actually runs. Deleting the module target would leave the static build passing
while the standalone property silently rotted; it exists for that reason and not
because anything dlopens it in a shipping game.
