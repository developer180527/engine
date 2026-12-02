## BUG-0108 — libeng handed libc++ engine-heap memory, and a Release libeng aborted at engine start
- found:     2026-12-02
- status:    fixed
- class:     memory
- where:     src/core/global_new.cpp, src/capi/eng_global_new.cpp, src/CMakeLists.txt
- symptom:   in a Release build, `eng_shared_test` aborted the moment the engine started: *"pointer being freed was not allocated"*, inside libc++'s `std::string::__grow_by_and_replace`, called from `provsel::explainText` during `EngineRuntime::init`. The Debug build, which is the only one CI tests, passed.
- cause:     libeng (the shared C API library) linked the engine's replacement `operator new` (then in `src/core/mem_counters.cpp`), which routes into the tagged heaps. A shared library cannot replace `operator new` for the process: libeng's copy is private to it (it exports `eng*` only), and libc++.dylib keeps the system's. So a `std::string` whose buffer libeng's inlined code allocated from the engine heap was later grown by libc++'s out-of-line member, which freed it with the system's `free`. Inlining decides which `std` members run on which side, so this was every `std` type, not one call site. The 2026-11-11 fix (WO-070: `mem::SystemNewScope` around thread creation) covered one case of it, `std::thread`'s bookkeeping. Building with `_LIBCPP_DISABLE_EXTERN_TEMPLATE` did not change which `__grow_by_and_replace` ran (tried).
- fix:       libeng defines its own global `operator new` and `delete`, every replaceable form, on the system allocator (`src/capi/eng_global_new.cpp`): `malloc`, still counted under `ENGINE_MEM_COUNT`, not tagged; `delete` goes through `mem::free`, which hands anything it does not own to `free`. The engine's operators moved out of `mem_counters.cpp` into their own archive member, `core/global_new.cpp`, so the linker pulls them only into an image that defines none. Statically linked programs (games, the editor, every tool and test) are unchanged. The owner chose this on 2026-12-02, reversing the 2026-11-11 decision to keep global new on the engine heap inside libeng.
- pinned-by: scripts/check_eng_global_new.py, tests/eng_shared_test.c
- lane:      unit
- proof:     `eng_global_new_owner` (ctest, running `check_eng_global_new.py`) reads libeng's link map (`-map`, added to the `eng` target). With `eng_global_new.cpp` taken out of libeng it fails in the default (Debug) build: `global_new.cpp.o` is linked in and all 20 replaceable forms come from it. With it, all 20 are libeng's own. `eng_shared_test` in Release: aborted before, passes after (30 steps and a clean shutdown).

**Why CI never saw it.** Every CI lane that runs the unit tests builds Debug. The
crash needs Release inlining. The `shipping-runtime` lane (Release, macOS) now also
builds and runs `eng_shared_test` and `eng_global_new_owner`, and the link-map check
does not depend on the build type at all.

**Found with it, not a code bug:** `transform_authority_test` failed in Release
because it asserted the watcher's per-field and per-phase records, which level 1
(NDEBUG's default, `ENGINE_TRANSFORM_AUTHORITY`) does not keep by design. The test
now checks the level it was built at: the records at level 2, and their absence at
level 1.
