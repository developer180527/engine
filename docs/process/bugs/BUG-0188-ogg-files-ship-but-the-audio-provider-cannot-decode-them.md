## BUG-0188 — .ogg files ship with a game, but the audio provider cannot decode them
- found:     2026-12-04
- status:    open
- class:     logic
- where:     src/tools/engine_build.cpp
- symptom:   a game's .ogg sound loads as E_BAD_DATA and is silent.
- cause:     engine_build (isRuntimeAsset) ships .wav, .mp3, .ogg and .flac. miniaudio decodes Vorbis only when stb_vorbis is included before miniaudio.h (MA_HAS_VORBIS follows STB_VORBIS_INCLUDE_STB_VORBIS_H), and the provider includes only miniaudio.h. stb_vorbis.c is in the tree (third_party/stb) and unused.
- pinned-by: none
- lane:      unit
- proof:     NOT FIXED. Found while building fuzz_audio_decode (WO-116), from the source; no Vorbis encoder was at hand to make a test file. The fix is a choice for the owner: compile stb_vorbis into the provider and fuzz it like the other three, or refuse .ogg in engine_build and say why.
