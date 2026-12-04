---
status: plan
id: WO-112
title: The C++ wrapper and the C client keep the API's rules — ownership, world identity, kit descriptors, once-only logging
program: process
priority: P1
rank: 1
size: S
state: done
done: 2026-12-04
evidence: tests/eng_cpp_lifetime_test.cpp sections 7-9, tests/eng_client_absent_race_test.c (fails under TSan with the old header)
depends: []
touches:
  - include/eng/eng.hpp
  - tests/eng_client_absent_race_test.c
  - scripts/gen_eng_client.py
  - include/eng/eng_client.h
  - tests/eng_cpp_lifetime_test.cpp
  - tests/eng_client_test.c
source: two external reviews, 2026-12-04, each claim checked against the source and reproduced (findings A1, A2, A4, A5)
---
## Why
Four places where `eng.hpp` or the generated `eng_client.h` do less than the C API they wrap. All four were reproduced on 2026-12-04. None crashes; each gives a wrong result or a leak without a clear signal.

## Done when
- [x] **A refused destroy keeps its handle under move-assignment.** `Engine`, `OwnedWorld` and `ChangeStream` move-assignment call `end()`, which drops the handle even when the engine refuses, though `reset()` keeps it. Reproduced: with a query iteration open, `e.reset()` was refused and kept the handle, but `e = eng::Engine()` dropped it, and `engDestroyEngine` on the raw pointer later succeeded, so the engine had been left with no owner. On a refused destroy, the object being assigned to takes the new handle and the source keeps the old one, so it can try again (its destructor logs if it is still refused). `System` keeps its callback holder alive on a refused destroy, so no freed code runs; this stays, and is documented as the one deliberate leak. Tests: move-assignment with a query open, from inside a system, and from the wrong thread, each failing first.
- [x] **`Entity::setParent` refuses a parent from another world.** Entity ids carry no world mark (queries, systems and streams have had one since BUG-0151), and two worlds give out the same ids. Reproduced: a child in world B and a parent from world A, id 505: accepted, and the child's parent became B's unrelated entity 505. `setParent` is the only wrapper call that takes another `Entity`. It refuses with `ENG_ERROR_INVALID_ARGUMENT`, naming both worlds. (The C API cannot check this until WO-114 decides how entities know their world.)
- [x] **`eng::module<Kit>()`'s contract is written where it is used.** The descriptor and its strings must outlive the engine (`eng_module.h`, the C rule), and there is one descriptor per `Kit` type. A second call for the same type overwrites the first. The helper's comment says both. Decide whether it copies its strings (then a temporary `std::string` works) or keeps the C rule. A second call with a different name is refused by name (it returns NULL and logs), not overwritten in silence.
- [x] **The C client's "said once" flag is not a data race.** `ENG_CLIENT_ABSENT`'s `static int said` is read and written from any thread calling a function the engine lacks. Reproduced under TSan: two threads calling an absent `engDrawLine` report "data race eng_client.h:267". It becomes atomic, in C99 and C++, made by `gen_eng_client.py` (`eng_client_current` checks the header). The probe is kept as a TSan test.

## Not in scope
World marks on entity handles in the C API: WO-114.

## Log
- 2026-12-04 — **Done (BUG-0178..0181).** Move-assignment on a refused end gives the old handle to the source, for `System` too, so its function is held, not leaked. `setParent` refuses another world's entity. `eng::module` copies its strings (decided: a temporary `std::string` now works) and returns NULL with a logged error for a second name. The client's flag is an atomic exchange (`ENG_CLIENT_FIRST`: `__atomic_exchange_n`, `_InterlockedExchange` on MSVC), checked in C99, C11 and C++; `eng_client_absent_race_test` fails under TSan with the old header. Each test failed before its fix.
