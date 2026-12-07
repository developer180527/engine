// ── native_menu_stub — platforms with no separate menu bar ───────────────────
// Windows and Linux put an app's menus in its window: the editor draws them
// there itself (native_menu.h).
#include "runtime/platform/native_menu.h"

namespace platwin {

bool installNativeMenuBar(MenuProvider, MenuRunner) { return false; }
void removeNativeMenuBar() {}
bool nativeMenuBarInstalled() { return false; }

}  // namespace platwin
