---
status: as-built
tier: working
verified: 2026-10-01
covers:
  - src/audio/
tests:
  - tests/audio_provider_asan_test.cpp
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

## Tier: `working`, and what would make it `hardened`

The evidence supports `working`: two real test lanes exist, both pass, and both
are registered in ctest.

| lane | what it holds |
|---|---|
| `audio_abi_conformance` (Rust) | dlopens the provider `.so` and holds it to the ABI: struct hash matches the C header, the reference and native providers both conform, and the native one **actually produces audio** rather than merely returning success |
| `audio_provider_asan` | the provider's allocator under ASan — the lane BUG-0022 came out of |
| `audio_abi_check` | the frozen-layout assertions compile and hold |

`hardened` additionally requires an endurance lane, and specifically a **fuzz**
lane for a subsystem that parses external input. This one does: `createSound`
takes encoded bytes and `ma_decoder` parses WAV, MP3, FLAC and Vorbis from them.
So the gap is precise and worth stating rather than leaving as "needs more tests":

> **A fuzz target over `createSound`'s encoded-bytes path.** Malformed audio is
> untrusted input reaching a third-party decoder on a path a game runs at load
> time, and nothing currently feeds it garbage. This is the single highest-value
> test this subsystem does not have.

The conformance suite substitutes a counting allocator, so a fuzz lane could reuse
that harness rather than building a new one — the decode path already runs behind
an interface that can be driven from Rust.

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
