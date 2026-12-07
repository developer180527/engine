// ── module_entry.cpp — The Last Rotor as a project's kit (WO-126) ───────────
//
// Built into last_rotor_kit with ENG_CLIENT defined: every eng* call goes
// through eng_client.h's table, filled from the engine's get_proc, so the
// library links nothing of the engine's and exports only engModuleEntry.
#define ENG_CLIENT_IMPLEMENTATION
#include <eng/eng_client.h>
#if LAST_ROTOR_KIT_UI
// libgui's C API through the engine's (eng_libgui_client.h): the HUD is built
// on the Ui the engine hands the game, which only the engine's libgui owns.
#define ENG_LIBGUI_CLIENT_IMPLEMENTATION
#include <eng_libgui/eng_libgui_client.h>
#endif

#include "game.h"

ENG_MODULE_EXPORT const EngModuleDesc* engModuleEntry(EngGetProcFn get_proc);
ENG_MODULE_EXPORT const EngModuleDesc* engModuleEntry(EngGetProcFn get_proc) {
    if (engClientLoad(get_proc, nullptr) != ENG_OK) return nullptr;
#if LAST_ROTOR_KIT_UI
    // Unsupported (an engine without game UI) or another libgui: the game
    // plays without its HUD, as engUiNeedsFrame then says to uiFrame.
    rotor::kitUi() = engLibguiClientLoad(get_proc) == ENG_OK;
    if (!rotor::kitUi())
        engLog(ENG_LOG_WARN, "last_rotor", "no HUD: this engine has no libgui for kits, or not the one the kit was built for");
#endif
    return rotor::rotorModule();
}
