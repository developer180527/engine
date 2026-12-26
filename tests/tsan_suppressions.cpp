// ── tsan_suppressions — what Thread Sanitizer cannot see synchronise ─────────
// Linked into every test executable, and only in the thread-sanitizer build
// (tests/CMakeLists.txt). TSan reads this function at start. Each entry is one
// proven false positive, scoped as narrowly as its stack allows; a real race
// must never be silenced here.
//
// The handler machinery of bgfx's Metal renderer: a handler's std::function
// is copied into a block on the render thread when the command buffer is
// committed, and Metal later calls it on its own thread. Commit happens before
// the call, which Metal guarantees, but that ordering lives inside Metal and
// libdispatch, which are not built with TSan, so it reports the copy against
// the call (and the copied object's vptr).
//
// `race_top`, not `race`: only a report whose TOP frame is the std::function
// call is suppressed. This used to be `race:MTL::CommandBuffer::addCompletedHandler`,
// which matches ANY frame, and every handler body runs under metal-cpp's
// "block in MTL::CommandBuffer::addCompletedHandler", so it silently hid real
// races in what handlers write: bgfx 1.172's GPU timer raced in four places,
// found only with this list emptied (WO-101 stage 5). Those are fixed by
// third_party/patches/bgfx__mtl-timer-query-race.patch, and stay visible here.
// The handler body's reads of its own captures are not suppressed either: the
// patch annotates that ordering (__tsan_release when registering the handler,
// __tsan_acquire when it starts running) instead.
//
// miniaudio's Linux backends (ALSA, PulseAudio, JACK), loaded with dlopen and
// not built with TSan. With no audio device (CI) a device's init fails on an
// I/O thread, miniaudio's context locks a mutex in the backend's data and
// dlcloses it; a kit's library is then dlopened at the same address and its
// client loader writes its globals there (engLibguiClientLoad,
// editor_play_from_test, 2026-12-22). TSan never saw the loader unmap the
// backend, so its record of that mutex is still there: two libraries, one
// address, no shared data. `called_from_lib` ignores only what those
// libraries call through TSan's interceptors (the mutex lock), not the
// engine's code.
extern "C" const char* __tsan_default_suppressions() {
    return "race_top:std::__1::__function::__value_func<void (MTL::CommandBuffer*)>::operator()\n"
           "called_from_lib:libasound.so\n"
           "called_from_lib:libpulse.so\n"
           "called_from_lib:libjack.so\n";
}
