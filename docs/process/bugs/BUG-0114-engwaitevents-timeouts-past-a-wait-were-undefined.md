## BUG-0114 — engWaitEvents with an infinite, NaN or very long timeout: undefined on SDL3, an abort on GLFW
- found:     2026-12-03
- status:    fixed
- class:     logic
- where:     src/runtime/platform/sdl3_platform.cpp, src/runtime/platform/glfw_platform.cpp, src/capi/eng_capi.cpp, include/eng/eng_engine.h
- symptom:   `engWaitEvents(e, INFINITY)` aborted a Debug GLFW build (GLFW's `assert(isfinite(timeout))`); NaN did the same. On SDL3, infinity, NaN and 1e10 s were converted to `Sint32` milliseconds, which UBSan reports ("inf is outside the range of representable values of type 'int'", sdl3_platform.cpp:211); on arm64 infinity and 1e10 happened to wait forever and NaN not at all. The header said nothing about any of it, nor about negative timeouts, which since d6bd2f8 wait until an event on both backends (before: no wait on SDL3, GLFW's assert on GLFW).
- cause:     neither platform's `waitEvents` handled values past what its backend accepts, and the C API passed the host's value through.
- fix:       one rule on both backends, written in eng_engine.h: 0 does not wait, negative or infinite waits until an event (on SDL3 so does anything past ~24 days of milliseconds), and the C API refuses NaN with ENG_ERROR_INVALID_ARGUMENT (the platforms treat it as no wait).
- pinned-by: tests/eng_wait_events_window_test.cpp
- lane:      gui
- proof:     `eng_wait_events_window_test` with the old code: the GLFW build aborts on GLFW's assert at the infinity case; the ASan+UBSan SDL3 build halts on the UBSan report; the SDL3 build fails "NaN is refused". After, 7 of 7 on SDL3 and its ASan+UBSan build, 6 of 6 on GLFW.

**Why nothing caught it.** Every caller in the tree passes a small finite timeout;
no test passed anything else to a real window.
