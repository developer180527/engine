---
status: plan
id: WO-111
title: The API reviews' findings are settled
program: process
priority: P1
size: L
state: done
done: 2026-12-04
evidence: tests/eng_kit_engine_test.cpp, tests/eng_two_worlds_test.cpp, tests/eng_growth_test.cpp, tests/eng_input_test.cpp
depends: []
touches:
  - include/eng
  - src/capi
  - tests/eng_cpp_lifetime_test.cpp
  - tests/eng_input_test.cpp
  - tests/eng_growth_test.cpp
  - tests/eng_two_worlds_test.cpp
  - tests/eng_kit_engine_test.cpp
source: two outside reviews of include/eng, 2026-12-03; order approved by the owner
---
## Why
Two reviews listed about 90 points. Each was checked against the code. This is what is true and worth doing, in the order the owner approved.

## Done when
- [x] **1. Five bugs** (BUG-0139..0144), and the destroy calls return an EngResult
- [x] **2. Kits:** loading is not all-or-nothing; `ENG_INIT` works as an expression in C
- [x] **3. Input and time:** input a kit can replay, what `pressed` means when a frame has several steps, a phase after physics, and the headers say the same thing
- [x] **4. Structs that can grow:** the engine's components, with `grounded` apart from what a designer sets
- [x] **5. Errors and rules** (BUG-0151..0154): calls that cannot report an error; "still loading" apart from "not found" (animation); objects of two worlds mixed; renderer rules (pointer lifetimes, threads, a failed frame, deleted assets); what a late `run_after` name does; wrong comments (the window count); who owns a descriptor's strings
- [x] **6. Kits reach the engine,** and keep data per world

## Not in scope
Features: WO-110, and later physics, audio, animation, navigation, assets, migration and parallel systems.
A 32-bit Windows calling convention. Sound handles wrapping after four billion sounds.

## Log
- 2026-12-03 — **Step 1.** Checked and safe already: a wrapper used after its engine is gone; marking changes after a query loop ended; `run_after` naming a system that does not exist yet.
- 2026-12-03 — **Step 2** (BUG-0145, BUG-0146). Attacking step 1 again found one way round the size check: BUG-0144.
- 2026-12-03 — **Step 3** (BUG-0147..0149). Intents, engGetLookTotal and ENG_PHASE_POST_PHYSICS are new.
- 2026-12-04 — **Step 4** (BUG-0150). Every call with a component's bytes says the size the kit was built with; an engine component's older sizes keep working, through a copy in a query. `grounded` is in core.CharacterState. engAddComponent and EngQueryTerm changed, so every kit must be rebuilt.
- 2026-12-04 — **Step 5** (BUG-0151..0154). Five calls return an EngResult, so kits must be rebuilt.
- 2026-12-04 — **Step 6.** A kit has the engine: the program's, or in the editor a stand-in with no window, whose quit stops Play. It cannot step, end or pump it from inside a frame. on_world_start and on_world_stop carry world_state (PerWorld in eng.hpp). New: engGetWorldEngine, engGetPrimaryWindow.
- The API version stays 0.1. Before a first SDK goes out it needs a new minor: the destroy calls now return a value, and a kit built today would read nothing sensible from an engine built before them.
