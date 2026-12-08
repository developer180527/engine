---
status: plan
id: WO-141
title: The eng API's promises checked by machine — one generated description, an interface diff in CI, thread affinity declared and enforced
program: providers
priority: P1
size: M
state: todo
depends: []
touches:
  - include/eng/
  - scripts/gen_lua_eng.py
  - tests/
source: research 2026-12-08 (how shipping engines keep a public API: Godot's extension_api.json and method hashes, Vulkan's growable structs and namespaced extensions, Unity's thread checks)
---
## Why
`eng` is the surface games, Lua and plugins (WO-136/137) will be built against, so it is the hardest thing to change later. The rules exist as prose: `struct_size` on growable structs, `ENG_API_VERSION`, `ENG_ERROR_WRONG_THREAD`, which functions any thread may call (`eng_engine.h`). Nothing checks them. Godot learned this the hard way: GDExtension broke every extension until 4.1 moved to functions looked up by name and kept old method hashes bound. Unity checks the thread at run time; nobody declares it where tools can read it.

## Done when
- [ ] **One description:** `eng_api.json` generated from the headers (functions, structs with field order, enums with values, handles, the version each was added in), by the parser `gen_lua_eng.py` already has; Lua, the docs' function list and WO-110's "one list" come from it
- [ ] **Interface diff:** the description of the last tagged release is kept; CI compares against it. A removed or changed function, a struct field moved or retyped, an enum value renumbered: reported by name. Before 1.0 the owner decides (no shims, the repo's rule); from 1.0 it fails unless the major version moves
- [ ] **Growth:** a growable struct only grows at its end and a frozen value type never changes size, both checked against the description
- [ ] **Thread affinity declared:** each function carries `ENG_THREAD_MAIN`, `ENG_THREAD_ANY` or `ENG_THREAD_JOB` in its header, read into the description; debug builds check it and fail with `ENG_ERROR_WRONG_THREAD`; a test calls a main-only function from a worker
- [ ] **Changing a signature:** the function gets a new name (`engFoo2`, Vulkan's way) and the old one is `ENG_DEPRECATED(since, replacement)`, a compiler warning, removed only at a major version
- [ ] **Extensions:** a provider's own function group is named `vendor.feature.vN` and fetched as a whole (shared with WO-134)

## Not in scope
Declaring 1.0 (WO-110). Bindings beyond C, C++ and Lua.
