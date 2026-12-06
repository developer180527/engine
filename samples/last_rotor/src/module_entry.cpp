// ── module_entry.cpp — The Last Rotor as a project's kit (WO-126) ───────────
//
// Built into last_rotor_kit with ENG_CLIENT defined: every eng* call goes
// through eng_client.h's table, filled from the engine's get_proc, so the
// library links nothing of the engine's and exports only engModuleEntry.
#define ENG_CLIENT_IMPLEMENTATION
#include <eng/eng_client.h>

#include "game.h"

ENG_MODULE_EXPORT const EngModuleDesc* engModuleEntry(EngGetProcFn get_proc);
ENG_MODULE_EXPORT const EngModuleDesc* engModuleEntry(EngGetProcFn get_proc) {
    if (engClientLoad(get_proc, nullptr) != ENG_OK) return nullptr;
    return rotor::rotorModule();
}
