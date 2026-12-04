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
| `fuzz_audio_decode` | mutated WAV, MP3, FLAC and Ogg Vorbis through `createSound`, both the full decode and the stream path, against the shipping module with a counting allocator: no crash, no sanitizer report, nothing kept, no allocation above 256 MB. The corpus runs in both sanitizer jobs on every push (WO-116) |

`createSound` takes a game's encoded bytes, and miniaudio's decoders parse them:
dr_wav, dr_mp3, dr_flac, and stb_vorbis for Ogg Vorbis. stb_vorbis is compiled
into `src/plugins/audio_impl.cpp` (BUG-0188: before, `.ogg` shipped and was
`E_BAD_DATA`). Its `malloc` and `free` go to the host through a shim there, as
the contract requires; each block remembers the allocator it came from.
miniaudio seeks a Vorbis stream back by reopening stb_vorbis, so **a looping
`.ogg` stream allocates on the audio thread at each wrap** (about 390 host
allocations in a second of a 0.3 s loop). Other formats do not.

Three rules the provider adds to miniaudio's, all from the fuzzer:

- **A source rate below 8 kHz is `E_BAD_DATA`.** Every sound is resampled to the
  device's rate, and a WAV whose header said 3 Hz asked for 268 MB from 9 KB
  (BUG-0186). At 8 kHz a sound's frames grow 6 times at most, at 48 kHz.
- **One stb_vorbis block is at most 8 MB.** It sizes its setup tables from the
  file's header, and a 1.5 KB `.ogg` asked for 640 MB (BUG-0189). A real file's
  tables total a few hundred KB; a refusal fails the file as `E_BAD_DATA`.
- **The full decode is the provider's own loop**, not `ma_decode_memory`, which
  leaks its decoder when its buffer cannot grow (BUG-0187). Worth reporting
  upstream.

## The property that must not rot

`miniaudio_provider.cpp` includes **exactly two things**: miniaudio and the ABI
header. (Its implementation unit, `audio_impl.cpp`, adds stb_vorbis: third-party,
not engine.) No engine symbol, no engine header. That is what makes it a provider a
third party could have written rather than more engine wearing a provider's name,
and it is enforced structurally — the `engine_audio_miniaudio_module` target links
against nothing, so a stray engine include fails the link rather than passing
review.

Both builds come from one source, so the conformance suite tests the code the game
actually runs. Deleting the module target would leave the static build passing
while the standalone property silently rotted; it exists for that reason and not
because anything dlopens it in a shipping game.
