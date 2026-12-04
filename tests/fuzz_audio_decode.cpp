// ── fuzz_audio_decode — a game's sound files are untrusted input ────────────
//
// createSound hands the bytes of a WAV, MP3, FLAC or Ogg Vorbis file to
// miniaudio's decoders (dr_wav, dr_mp3, dr_flac, and stb_vorbis, compiled in
// by src/plugins/audio_impl.cpp), from a path a game runs at load time.
//
// Each case takes one small valid file of each kind (tests/fuzz/audio/),
// mutates it, and gives it to the SHIPPING provider module, dlopened as the
// engine does, with a malloc-backed counting allocator (audio_test_host.h) so
// ASan has redzones to guard. Both ways in:
//   flags 0        decodes the whole file now (ma_decode_memory): every byte
//                  is parsed and every frame is decoded and converted.
//   F_STREAM       opens a decoder over the bytes (ma_decoder_init_memory):
//                  headers and the first frame. The rest is read by the
//                  device thread when it plays, through the same decoders the
//                  full decode already ran over these bytes.
//
// Properties, per case:
//   1. The unmutated file decodes (else the seed tests nothing).
//   2. No crash, no ASan or UBSan report (the sanitizer lanes run this).
//   3. Every pointer the provider frees is one it was given, and after
//      destroySound everything the case took is given back.
//   4. No single allocation above kCap. A header that claims gigabytes is
//      refused by the host allocator and counted, and the case fails: a sound
//      file must not be able to ask for that much.
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

#include "audio_test_host.h"
#include "fuzz/fuzz.h"
#include "test_env.h"

namespace {

// 2: Vorbis added (stb_vorbis, BUG-0188). A version-1 seed makes the same case
// as before unless its own "audio_format_v2" draw picks Vorbis (1 in 4).
constexpr uint32_t kGeneratorVersion = 2;
constexpr uint64_t kCap = 256ull << 20;   // the largest one allocation may be

struct Base { const char* file; std::vector<uint8_t> bytes; };
Base g_bases[] = { {"tone.wav", {}}, {"tone.mp3", {}}, {"tone.flac", {}}, {"tone.ogg", {}} };

const EngineAudioProviderV1* g_p = nullptr;
void* g_self = nullptr;
host::Counters g_counters;

bool setUp() {
    for (Base& b : g_bases) {
        std::ifstream in(std::string(ENGINE_FUZZ_AUDIO_DIR) + "/" + b.file, std::ios::binary);
        b.bytes.assign(std::istreambuf_iterator<char>(in), {});
        if (b.bytes.empty()) { std::printf("  FAIL  cannot read %s/%s\n", ENGINE_FUZZ_AUDIO_DIR, b.file); return false; }
    }
#if defined(_WIN32)
    _putenv_s("ENGINE_AUDIO_NO_HARDWARE", "1");
#else
    testenv::set("ENGINE_AUDIO_NO_HARDWARE", "1");
#endif
    g_p = loadProvider(ENGINE_AUDIO_MODULE_PATH);
    if (!g_p) return false;
    static EngineAudioHostServices services{};
    services.structSize  = (uint32_t)sizeof(EngineAudioHostServices);
    services.userData    = &g_counters;
    services.alloc       = host::alloc;
    services.free        = host::freeFn;
    services.parallelFor = host::parallelFor;
    services.workerCount = host::workerCount;
    services.nowNs       = host::nowNs;
    EngineAudioDeviceDesc desc{};
    desc.structSize   = (uint32_t)sizeof(EngineAudioDeviceDesc);
    desc.sampleRate   = 48000;
    desc.bufferFrames = 512;
    if (g_p->create(&desc, &services, &g_self) != ENGINE_AUDIO_OK || !g_self) {
        std::printf("  FAIL  the provider did not start (no null backend?): nothing would be tested\n");
        return false;
    }
    g_counters.refuseAbove = kCap;
    return true;
}

uint64_t liveBytes() { std::lock_guard<std::mutex> lk(g_counters.m); return g_counters.live; }

// Puts v (n bytes, little-endian) at `at`, if it fits.
void put(std::vector<uint8_t>& m, size_t at, uint32_t v, int n) {
    for (int i = 0; i < n && at + i < m.size(); ++i) m[at + i] = (uint8_t)(v >> (8 * i));
}

void mutate(std::vector<uint8_t>& m, size_t kind, fuzz::Rng& r) {
    // WAV's header fields, by offset: the ones a decoder sizes things by.
    static const struct { uint8_t at, n; } kWavFields[] = {
        {4, 4}, {16, 4}, {20, 2}, {22, 2}, {24, 4}, {28, 4}, {32, 2}, {34, 2}, {40, 4} };
    const int edits = (int)r.range(1, 6);
    for (int e = 0; e < edits && !m.empty(); ++e) {
        // Half the edits land in the first 64 bytes, where the headers are.
        const uint32_t span = (uint32_t)m.size() - 1;
        const size_t at = r.chance(50) ? r.range(0, span < 63 ? span : 63) : r.range(0, span);
        switch (r.range(0, 6)) {
        case 0: m[at] ^= (uint8_t)(1u << r.range(0, 7)); break;
        case 1: m[at] = (uint8_t)r.range(0, 255); break;
        case 2: put(m, at, r.interestingU32(), 4); break;
        case 3: put(m, at, r.interestingU32(), 2); break;
        case 4:
            if (kind == 0) {
                const auto f = kWavFields[r.below(sizeof kWavFields / sizeof kWavFields[0])];
                put(m, f.at, r.chance(50) ? r.interestingU32() : r.range(0, 70000), f.n);
            } else {
                m[at] = (uint8_t)~m[at];
            }
            break;
        case 5: {   // a region repeated, as a duplicated chunk or frame
            const size_t len = r.range(1, 256);
            if (at + len <= m.size())
                m.insert(m.begin() + (long)r.range(0, span), m.begin() + (long)at, m.begin() + (long)(at + len));
            break;
        }
        default:    // cut
            m.resize(r.range(1, (uint32_t)m.size()));
            break;
        }
    }
}

void oneCase(uint64_t masterSeed, fuzz::Report& rep) {
    fuzz::ReproKey key;
    key.masterSeed       = masterSeed;
    key.generatorVersion = kGeneratorVersion;
    key.target           = "audio_decode";
    fuzz::Rng r(fuzz::deriveSeed(masterSeed, "audio_mutation"));

    size_t kind = r.below(3);
    if (fuzz::Rng(fuzz::deriveSeed(masterSeed, "audio_format_v2")).chance(25)) kind = 3;
    const Base& base = g_bases[kind];
    std::vector<uint8_t> m = base.bytes;
    mutate(m, kind, r);
    // Triage: ENGINE_FUZZ_DUMP=<file> with --seed writes the case's bytes.
    if (const char* dump = std::getenv("ENGINE_FUZZ_DUMP"))
        std::ofstream(dump, std::ios::binary).write(reinterpret_cast<const char*>(m.data()), (std::streamsize)m.size());

    const uint64_t before = liveBytes();
    const uint64_t refusedBefore = g_counters.refused, badBefore = g_counters.badFrees;
    for (uint32_t flags : {0u, (uint32_t)ENGINE_AUDIO_F_STREAM}) {
        EngineSoundId id = 0;
        const EngineAudioResult rc = g_p->createSound(g_self, m.data(), m.size(), flags, "fuzz", &id);
        if (rc == ENGINE_AUDIO_OK && !id) rep.fail(key, std::string(base.file) + ": OK with no sound");
        if (rc != ENGINE_AUDIO_OK && id) rep.fail(key, std::string(base.file) + ": a failure gave a sound");
        if (id) g_p->destroySound(g_self, id);
    }
    if (g_counters.badFrees != badBefore)
        rep.fail(key, std::string(base.file) + ": the provider freed a pointer it was not given");
    if (liveBytes() != before)
        rep.fail(key, std::string(base.file) + ": " + std::to_string(liveBytes() - before) +
                      " bytes not given back after destroySound");
    if (g_counters.refused != refusedBefore)
        rep.fail(key, std::string(base.file) + ": asked for " + std::to_string(g_counters.largestRefused) +
                      " bytes in one allocation (" + std::to_string(m.size()) + " bytes of input)");
}

}  // namespace

int main(int argc, char** argv) {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    if (!setUp()) return 1;
    // 1. Each base file, unmutated, decodes both ways: else its cases test nothing.
    for (const Base& b : g_bases)
        for (uint32_t flags : {0u, (uint32_t)ENGINE_AUDIO_F_STREAM}) {
            EngineSoundId id = 0;
            if (g_p->createSound(g_self, b.bytes.data(), b.bytes.size(), flags, b.file, &id) != ENGINE_AUDIO_OK || !id) {
                std::printf("  FAIL  %s (flags %u) does not decode unmutated\n", b.file, flags);
                return 1;
            }
            g_p->destroySound(g_self, id);
        }
    // 1b. Opening a Vorbis stream builds stb_vorbis's tables (codebooks,
    // windows): about 176 KB here. They must come from the host, as every provider
    // allocation must (audio_impl.cpp); before, stb took them from libc.
    {
        const Base& ogg = g_bases[3];
        uint64_t before;
        { std::lock_guard<std::mutex> lk(g_counters.m); before = g_counters.bytes; }
        EngineSoundId id = 0;
        g_p->createSound(g_self, ogg.bytes.data(), ogg.bytes.size(), ENGINE_AUDIO_F_STREAM, "ogg", &id);
        uint64_t after;
        { std::lock_guard<std::mutex> lk(g_counters.m); after = g_counters.bytes; }
        if (id) g_p->destroySound(g_self, id);
        std::printf("  [vorbis] opening tone.ogg took %llu bytes from the host\n", (unsigned long long)(after - before));
        if (after - before < 100 * 1024) {   // ~176 KB of tables at this size; miniaudio alone takes ~34 KB
            std::printf("  FAIL  stb_vorbis's tables did not come from the host (%llu bytes)\n",
                        (unsigned long long)(after - before));
            return 1;
        }
    }
    const int rc = fuzz::run("audio_decode", argc, argv, oneCase);
    g_p->destroy(g_self);
    if (g_counters.live != 0 || g_counters.badFrees != 0) {
        std::printf("  FAIL  after destroy: %llu bytes live, %llu foreign frees\n",
                    (unsigned long long)g_counters.live, (unsigned long long)g_counters.badFrees);
        return 1;
    }
    return rc;
}
