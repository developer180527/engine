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
extern "C" const char* __tsan_default_suppressions() {
    return "race_top:std::__1::__function::__value_func<void (MTL::CommandBuffer*)>::operator()\n";
}
