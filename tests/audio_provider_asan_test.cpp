// ── audio_provider_asan_test — the test that would have caught the over-read ──
//
// `maRealloc` in the miniaudio provider read past the end of every block it
// grew, on every sound decode, for as long as the provider has existed. ASan
// runs on every CI push and never saw it. TWO reasons, and this file exists to
// remove both:
//
//   1. `audio_abi_conformance` — the ONLY test that drives createSound — is
//      excluded from sanitizer builds (`NOT ENGINE_SANITIZE` in
//      tests/CMakeLists.txt, because the Rust harness aborts under a dlopen'd
//      instrumented library). The one test that exercises the code was the one
//      test the sanitizer could not see.
//
//   2. Even had it run, the engine's host allocator hands out slices of a large
//      TLSF mmap. An over-read of 64 KB inside a 2 MB mapped block touches
//      nothing ASan objects to and nothing the OS objects to. THAT is why the
//      bug needed a Linux container with a different heap layout to show itself
//      as a SIGSEGV, months after it was written.
//
// So this test is C++ (no Rust harness, so no sanitizer exclusion) and it
// deliberately backs host `alloc` with plain `malloc`. Under ASan every block
// then carries redzones, and reading past one is a reported error rather than a
// coin flip against the heap layout. Under a normal build it still exercises the
// decode path and asserts the allocator's own invariants.
//
// WHAT IT ASSERTS, beyond "did not crash":
//   * every pointer the provider frees was one it was given (no prefix/offset
//     mismatch, which is the failure mode a size-prefixed allocator introduces)
//   * allocations and frees BALANCE across the sound's lifetime
//   * the decode actually grew a block, i.e. maRealloc was really exercised —
//     otherwise this whole file could pass while testing nothing
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <mutex>
#include <chrono>
#include <thread>
#include <vector>

#include <engine/engine_audio_provider.h>
#include "audio_test_host.h"
#include "test_env.h"

namespace { int g_failures = 0; }
#define CHECK(cond, ...) do {                                       \
    if (!(cond)) { std::printf("  FAIL  " __VA_ARGS__);             \
                   std::printf("  (%s:%d)\n", __FILE__, __LINE__);  \
                   ++g_failures; }                                   \
    else { std::printf("  ok    " __VA_ARGS__); std::printf("\n"); } \
} while (0)

// ── A WAV big enough to make the decoder grow its buffer several times ──────
// miniaudio's full-decode path reallocs as it goes, so the point is SIZE, not
// content: three seconds of 48 kHz stereo PCM16 is ~1.1 MB, which grows the
// output buffer repeatedly. A short beep would decode inside the first
// allocation and prove nothing.
static std::vector<uint8_t> makeWav(uint32_t seconds = 3,
                                   uint32_t rate = 48000,
                                   uint16_t channels = 2) {
    const uint32_t frames = rate * seconds;
    const uint32_t dataBytes = frames * channels * 2;
    std::vector<uint8_t> w;
    w.reserve(44 + dataBytes);

    auto u32 = [&](uint32_t v) { for (int i = 0; i < 4; ++i) w.push_back((uint8_t)(v >> (8 * i))); };
    auto u16 = [&](uint16_t v) { for (int i = 0; i < 2; ++i) w.push_back((uint8_t)(v >> (8 * i))); };
    auto tag = [&](const char* s) { for (int i = 0; i < 4; ++i) w.push_back((uint8_t)s[i]); };

    tag("RIFF"); u32(36 + dataBytes); tag("WAVE");
    tag("fmt "); u32(16); u16(1); u16(channels); u32(rate);
    u32(rate * channels * 2); u16((uint16_t)(channels * 2)); u16(16);
    tag("data"); u32(dataBytes);

    // A ramp rather than silence: an encoder or decoder that skips zero runs
    // would shrink the work and weaken the test.
    for (uint32_t f = 0; f < frames; ++f)
        for (uint16_t c = 0; c < channels; ++c) {
            const int16_t s = (int16_t)((f * 37 + c * 991) % 32000 - 16000);
            u16((uint16_t)s);
        }
    return w;
}

int main() {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    std::printf("audio_provider_asan_test\n");

#if !defined(ENGINE_AUDIO_MODULE_PATH)
    std::printf("ENGINE_AUDIO_MODULE_PATH not defined — nothing to test.\n");
    return 1;
#else
    // No CI runner has dependable audio hardware; see maCreate. Set before
    // create() so the provider may fall back to miniaudio's null backend and
    // stops asserting hardware timing.
#if defined(_WIN32)
    _putenv_s("ENGINE_AUDIO_NO_HARDWARE", "1");
#else
    testenv::set("ENGINE_AUDIO_NO_HARDWARE", "1");
#endif

    const EngineAudioProviderV1* p = loadProvider(ENGINE_AUDIO_MODULE_PATH);
    CHECK(p != nullptr, "the provider module loads (%s)", ENGINE_AUDIO_MODULE_PATH);
    if (!p) return 1;
    CHECK(p->structSize >= sizeof(EngineAudioProviderV1) ||
          p->structSize > 0, "the table reports a size (%u)", p->structSize);

    host::Counters counters;
    EngineAudioHostServices services{};
    services.structSize  = (uint32_t)sizeof(EngineAudioHostServices);
    services.userData    = &counters;
    services.alloc       = host::alloc;
    services.free        = host::freeFn;
    services.parallelFor = host::parallelFor;
    services.workerCount = host::workerCount;
    services.nowNs       = host::nowNs;

    EngineAudioDeviceDesc desc{};
    desc.structSize   = (uint32_t)sizeof(EngineAudioDeviceDesc);
    desc.sampleRate   = 48000;
    desc.bufferFrames = 512;

    void* self = nullptr;
    const EngineAudioResult rc = p->create(&desc, &services, &self);
    if (rc == ENGINE_AUDIO_E_NO_DEVICE) {
        // Correct behaviour on a machine with nothing to play through, and NOT
        // this test's subject. Loud, because a permanently skipped test is how
        // the original bug survived.
        std::printf("  SKIP  create() reported E_NO_DEVICE — no audio device and "
                    "no null-backend fallback on this host. The decode path was "
                    "NOT exercised.\n");
        return 0;
    }
    CHECK(rc == ENGINE_AUDIO_OK && self != nullptr,
          "create() succeeded (rc %d)", rc);
    if (rc != ENGINE_AUDIO_OK || !self) return 1;

    // ── The decode. This is the line the over-read died on. ─────────────────
    const std::vector<uint8_t> wav = makeWav();
    const uint64_t allocsBefore = counters.allocs;

    EngineSoundId sound = 0;
    const EngineAudioResult src = p->createSound(
        self, wav.data(), (uint64_t)wav.size(), 0, "asan_probe", &sound);
    CHECK(src == ENGINE_AUDIO_OK && sound != 0,
          "createSound decoded %zu bytes of WAV (rc %d, id %llu)",
          wav.size(), src, (unsigned long long)sound);

    // If the decode did not GROW an allocation, maRealloc never ran and this
    // file is decoration. ~1.1 MB of PCM cannot land in one small block.
    CHECK(counters.allocs > allocsBefore,
          "the decode allocated through host services (%llu calls)",
          (unsigned long long)(counters.allocs - allocsBefore));
    CHECK(counters.largest >= 256 * 1024,
          "and grew a block to at least 256 KB (largest %llu B) — proof the "
          "realloc path was actually exercised",
          (unsigned long long)counters.largest);

    // The invariant a size-prefixed allocator can break: every pointer freed
    // must be one we handed out. An off-by-one on the prefix arithmetic in the
    // provider surfaces here and nowhere else.
    CHECK(counters.badFrees == 0,
          "every pointer the provider freed was one it was given (%llu bad)",
          (unsigned long long)counters.badFrees);

    if (sound) p->destroySound(self, sound);

    // ── A decode whose buffer cannot grow gives everything back (WO-116) ────
    // miniaudio's ma_decode_memory returned without ending its decoder when a
    // realloc failed, leaking the decoder's own allocations: found by
    // fuzz_audio_decode. The host refuses any block above 256 KB here, so the
    // 3-second decode fails part way.
    {
        uint64_t liveBefore;
        { std::lock_guard<std::mutex> lk(counters.m); liveBefore = counters.live; }
        counters.refuseAbove = 256 * 1024;
        EngineSoundId starved = 0;
        const EngineAudioResult rs = p->createSound(self, wav.data(), (uint64_t)wav.size(), 0, "starved", &starved);
        counters.refuseAbove = 0;
        uint64_t liveAfter;
        { std::lock_guard<std::mutex> lk(counters.m); liveAfter = counters.live; }
        CHECK(rs == ENGINE_AUDIO_E_OOM && starved == 0 && counters.refused > 0,
              "a decode the host cannot give memory to is E_OOM (rc %d, %llu refused)",
              rs, (unsigned long long)counters.refused);
        CHECK(liveAfter == liveBefore, "and it gives back everything it took (%lld bytes kept)",
              (long long)(liveAfter - liveBefore));
    }
    // ── A looping Vorbis stream, wrapping on the device thread (BUG-0188) ────
    // miniaudio seeks a Vorbis stream back by closing and reopening
    // stb_vorbis, so each wrap of a looping .ogg allocates stb's tables again
    // on the audio thread. They go through the host (audio_impl.cpp), and
    // every block must come back to the allocator that made it.
#if defined(ENGINE_FUZZ_AUDIO_DIR)
    {
        std::vector<uint8_t> ogg;
        if (FILE* f = std::fopen(ENGINE_FUZZ_AUDIO_DIR "/tone.ogg", "rb")) {
            uint8_t buf[4096];
            for (size_t n; (n = std::fread(buf, 1, sizeof buf, f)) > 0;) ogg.insert(ogg.end(), buf, buf + n);
            std::fclose(f);
        }
        // The device thread lets go of what earlier sounds left it on its own
        // time: on Windows a 64-byte block of the WAV destroyed above came
        // back inside this section and read as -64 bytes kept (CI run
        // 49469455803). Each count is taken once the host's live bytes have
        // held still for 100 ms (at most 3 s), so only this stream's blocks
        // are in it, and still every one of them must come back.
        const auto settledLive = [&] {
            uint64_t last = ~uint64_t(0);
            int still = 0;
            for (int i = 0; i < 150 && still < 5; ++i) {
                uint64_t now;
                { std::lock_guard<std::mutex> lk(counters.m); now = counters.live; }
                still = now == last ? still + 1 : 0;
                last = now;
                std::this_thread::sleep_for(std::chrono::milliseconds(20));
            }
            return last;
        };
        const uint64_t liveBefore = settledLive();
        uint64_t allocsBefore;
        { std::lock_guard<std::mutex> lk(counters.m); allocsBefore = counters.allocs; }
        EngineSoundId music = 0;
        const EngineAudioResult rm = p->createSound(self, ogg.data(), (uint64_t)ogg.size(),
                                                    ENGINE_AUDIO_F_STREAM, "loop.ogg", &music);
        CHECK(!ogg.empty() && rm == ENGINE_AUDIO_OK && music != 0, "tone.ogg opens as a stream (rc %d)", rm);
        EngineAudioPlayDesc pd{};
        pd.structSize = (uint32_t)sizeof pd;
        pd.sound = music;
        pd.volume = 0.0f;
        pd.pitch = 1.0f;
        pd.flags = ENGINE_AUDIO_F_LOOP;
        const EngineVoiceId v = music ? p->play(self, &pd) : 0;
        EngineAudioStats st{};
        st.structSize = (uint32_t)sizeof st;
        p->getStats(self, &st);
        const uint64_t start = st.samplesPlayed, want = (uint64_t)st.sampleRate;   // one second: three wraps of 0.3 s
        for (int i = 0; i < 300 && st.samplesPlayed - start < want; ++i) {
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
            p->getStats(self, &st);
        }
        uint64_t allocsDuring;
        { std::lock_guard<std::mutex> lk(counters.m); allocsDuring = counters.allocs - allocsBefore; }
        if (st.samplesPlayed - start < want) {
            std::printf("  SKIP  the device did not run (%llu samples): the wrap was NOT exercised\n",
                        (unsigned long long)(st.samplesPlayed - start));
        } else {
            CHECK(v != 0, "it plays, looping, for a second (%llu samples, %llu host allocations)",
                  (unsigned long long)(st.samplesPlayed - start), (unsigned long long)allocsDuring);
        }
        if (v) p->stop(self, v, 0);
        if (music) p->destroySound(self, music);
        const uint64_t liveAfter = settledLive();
        CHECK(counters.badFrees == 0 && liveAfter == liveBefore,
              "every block stb_vorbis took came back to the host (%lld bytes kept, %llu foreign frees)",
              (long long)(liveAfter - liveBefore), (unsigned long long)counters.badFrees);
    }
#endif
    p->destroy(self);

    CHECK(counters.badFrees == 0,
          "still no foreign frees after teardown (%llu)",
          (unsigned long long)counters.badFrees);
    // Everything the provider took, it gave back. A leak here is a leak in a
    // shipping game's audio, and the tagged-heap telemetry would show it as
    // "audio grows forever" with no line number.
    CHECK(counters.live == 0 && counters.blocks.empty(),
          "every host allocation was returned (%llu B live, %zu blocks, "
          "%llu allocs / %llu frees)",
          (unsigned long long)counters.live, counters.blocks.size(),
          (unsigned long long)counters.allocs, (unsigned long long)counters.frees);

    std::printf("\npeak host usage: %.2f MB across %llu allocations\n",
                counters.peak / (1024.0 * 1024.0),
                (unsigned long long)counters.allocs);

    if (g_failures) {
        std::printf("\naudio_provider_asan_test: FAIL — %d\n", g_failures);
        return 1;
    }
    std::printf("\naudio_provider_asan_test: PASS\n");
    return 0;
#endif
}
