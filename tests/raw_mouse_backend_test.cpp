// The engine's raw mouse on macOS is hid_iohid, whatever the window backend is
// (BUG-0111, WO-102). HidSource asks hid for the mouse only. The sdl3 hid
// backend serves gamepads only and refuses that, so the engine silently fell
// back to the window's accelerated mouse.
//
// init() may still fail here: macOS denies it without the Input Monitoring
// grant, as on a CI runner. Which backend answered is what is checked.
#include <cstdio>
#include <cstring>

#include <hid/hid.h>

int main() {
    hid::Context ctx;
    const bool  ok  = ctx.init({.keyboard = false, .gamepad = false});
    const char* err = ok ? "" : ctx.lastError();
    std::printf("init: %s %s\n", ok ? "ok" : "failed:", err);
    if (!ok && !std::strstr(err, "IOHIDManager")) {
        std::printf("FAIL  the hid backend cannot serve a mouse\n");
        return 1;
    }
    std::printf("ok    a mouse-capable hid backend\n");
    return 0;
}
