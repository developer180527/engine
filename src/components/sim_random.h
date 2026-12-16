#pragma once
// ── The simulation's random numbers (WO-143; eng_world.h engRandomFloat) ────
// A world singleton, on a world only while it simulates (startSimulation sets
// it), so random numbers are world state: hashed, and copied with the world.
//
// Everything drawn comes from the session's seed, which a take records. Each
// stream has a name and a state of its own, so what one part of a game draws
// does not shift what another gets.

#include <cstdint>
#include <map>
#include <string>
#include <string_view>

struct SimRandom {
    uint64_t seed = 0;                                   // EngineRuntime::simSeed
    std::map<std::string, uint64_t, std::less<>> streams;   // name -> state; made at the first draw

    // splitmix64: the mix, and one step of a stream.
    static uint64_t mix(uint64_t z) {
        z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
        z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
        return z ^ (z >> 31);
    }
    static uint64_t step(uint64_t& state) { return mix(state += 0x9E3779B97F4A7C15ull); }

    // A number for `what`, the same for the same seed: where a world's handles
    // are counted from, a stream's first state. Draws from nothing.
    static uint64_t derive(uint64_t seed, std::string_view what) {
        uint64_t h = 0xcbf29ce484222325ull;              // FNV-1a
        for (const char c : what) h = (h ^ (uint8_t)c) * 0x100000001b3ull;
        return mix(mix(seed + 0x9E3779B97F4A7C15ull) ^ h);
    }

    uint64_t next(std::string_view stream) {
        auto it = streams.find(stream);
        if (it == streams.end()) it = streams.emplace(std::string(stream), derive(seed, stream)).first;
        return step(it->second);
    }
    // [0, 1), in steps of 2^-24: every one a float holds exactly, never 1.
    float unit(std::string_view stream) { return (float)(next(stream) >> 40) * 0x1p-24f; }
    // [low, high], each as likely as any other (what would favour some is drawn again).
    int64_t range(std::string_view stream, int64_t low, int64_t high) {
        const uint64_t span = (uint64_t)high - (uint64_t)low + 1;   // 0: all 2^64
        uint64_t v = next(stream);
        if (span) {
            const uint64_t skip = (0 - span) % span;                // 2^64 mod span
            while (v < skip) v = next(stream);
            v %= span;
        }
        return (int64_t)((uint64_t)low + v);
    }
};
