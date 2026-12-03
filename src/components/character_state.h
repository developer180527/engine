#pragma once
#include <cstdint>
#include <type_traits>

// ── CharacterState ───────────────────────────────────────────────────────────
// What the last physics step found about a character: core.CharacterState in
// the C API. Apart from CharacterController, which is what a designer sets and
// a scene saves. Physics adds it at a character's first step and removes it
// with the CharacterController. Never saved; simulation state (hashed).
//
// Written by physics: read it, do not write it.
struct CharacterState {
    // The MEANING of this component in the kit ABI (WO-051). Bump it when the same
    // bytes start to mean something else, and add a note to docs/guides/kit-abi-revisions.md.
    static constexpr uint32_t kAbiRevision = 0;

    bool    grounded    = false;   // it stands on something
    uint8_t reserved[3] = {};
};
static_assert(sizeof(CharacterState) == 4 && std::is_trivially_copyable_v<CharacterState>, "CharacterState is 4 plain bytes");
