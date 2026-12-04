---
status: as-built
tier: prototype
verified: 2026-11-14
covers:
  - modules/net/
tests:
  - tests/rust_ffi_test.cpp
---
# net — networking core (Rust behind a C ABI)

## Purpose
The engine's networking module. Rust core, C ABI, linked as a **staticlib**
into the C++ build. Today it is the *toolchain seam only* — the transport
itself is an open design decision (see "Open decisions" below).

## The boundary contract
`include/engine_net.h` is hand-written and is the source of truth. Five rules,
each enforced in `src/lib.rs`:

1. **No allocation crosses.** Callers own buffers; Rust writes into them. The
   engine's TLSF allocator and Rust's allocator never meet.
2. **No panic crosses.** Built `panic = "abort"` in both profiles — unwinding
   across `extern "C"` into C++ is undefined behaviour, so a panic aborts at
   the bug instead of corrupting the host.
3. **Every call returns a status code.** Negative = failure. Nothing throws.
4. **Versioned init.** `engine_net_init()` rejects a header/library mismatch,
   the same discipline the kit ABI uses — a stale staticlib (C++ rebuilt, Rust
   not) is caught at boot, not as a subtly wrong layout later.
5. **Pointers and lengths are validated, never trusted.** A null pointer with a
   non-zero length is rejected: `slice::from_raw_parts` on null is UB even for
   length 0.

## Build integration
`CMakeLists.txt` runs cargo via `add_custom_command` and imports the result as
a static library, so the rest of the tree sees an ordinary CMake target.

- `ENGINE_WITH_RUST` (default ON) gates it; the module also **skips itself when
  cargo is absent**, so the engine still configures and builds without Rust.
  Verified: `-DENGINE_WITH_RUST=OFF` configures clean and `rust_ffi_test`
  disappears from the test list.
- `CARGO_TARGET_DIR` is redirected into the CMake build dir; `cargo test` run
  by hand still uses `modules/net/target/` (gitignored).
- Rust staticlibs do **not** carry their std dependencies — the C++ link step
  supplies them (CoreFoundation/Security on macOS, pthread/dl/m on Linux,
  ws2_32/userenv/ntdll/bcrypt/advapi32/synchronization on Windows; the last since
  Rust 1.91's `std` locks use `WaitOnAddress`, 2026-11-14). A missing one appears as
  undefined symbols that never mention Rust, so they are listed explicitly.

## Known limitations
- No networking. This is a seam, not a transport.
- Multi-config generators (Xcode/MSVC) always build the debug Rust profile;
  the CMake glue needs per-config `IMPORTED_LOCATION_<CONFIG>` before Windows
  ships this module.
- Not yet linked into `engine_runtime` — nothing depends on it, which is why
  enabling it is currently risk-free.
