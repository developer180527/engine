#pragma once
// ── The renderer conformance suite (DR-0039, WO-075) ──────────────────────
// Every renderer behind include/eng/eng_renderer.h passes this: the null one
// first (tests/renderer_conformance_test.cpp), then each renderer as it moves
// behind the contract. It plays the engine's side: makes the renderer, gives
// it surfaces and frame packets, a world with content and a host with assets,
// and checks every rule the header states, by result code and by what the
// world holds afterwards.
//
// It uses the C API only (and the manifest, as JSON), so a renderer built in
// its own repository runs it the same way.
#include <eng/engine.h>
#include <eng/eng_renderer.h>

#include <cstdint>

struct RendererConformance {
    const EngRendererProvider* provider = nullptr;
    // A world to read. The suite adds its own entities (a camera, meshes, a
    // light, a component of its own) and leaves them there.
    EngWorld* world = nullptr;
    // The renderer's manifest (<kind>-<name>.provider.json), which the table
    // must agree with.
    const char* manifest_path = nullptr;
    // For window surfaces: a real platform window. NULL skips the checks that
    // need one (a renderer without CAP_WINDOW is still checked to refuse).
    void* native_window = nullptr;
    void* native_display = nullptr;
    // Optional: another world (contract 7's set_world), with nothing of the
    // suite's in it. NULL checks set_world's refusals only. The suite leaves
    // the renderer on `world` again.
    EngWorld* other_world = nullptr;
    // Optional: a hash of the world's whole simulation state, checked
    // unchanged across the frames as well as the suite's own byte compare.
    uint64_t (*hash_world)(void* user) = nullptr;
    void* hash_user = nullptr;
    // Print every check, not only failures.
    bool verbose = true;
};

// Runs every check. Returns the number that failed (0: conformant).
int runRendererConformance(const RendererConformance& c);
