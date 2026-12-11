---
status: plan
id: WO-122
title: Each eng function is beta or stable, by a tag beside its name, never by renaming it
program: process
priority: P1
size: M
state: parked
depends: []
touches:
  - include/eng/eng_base.h
  - scripts/gen_lua_eng.py
  - scripts/engine_audit.py
source: the owner, 2026-12-05 ("api_name_beta", so real systems don't depend on an API before it is proven)
parked-until: the first public 1.0, after 3 to 5 shipped games (DR-0046)
---
## Why
Real systems must not depend on an API before it has earned trust, but a `_beta` suffix makes promotion a rename that breaks every caller the day the API becomes stable (Vulkan's KHR/EXT aliases are that cost). The stability goes beside the name instead.

## Done when
- [ ] `ENG_BETA` before a declaration: a compile error unless the caller defines `ENG_ALLOW_BETA` before including `<eng/engine.h>`
- [ ] Lua: a beta function is installed only when `project.json` has `"api": {"beta": true}`; otherwise calling it raises with the reason
- [ ] a generated list of every function, stable or beta and the API version it came in, checked by ctest (stale or untagged fails)
- [ ] audit rule: engine-shipped code (editor, in-repo kits, samples) calls no beta function
- [ ] the promotion bar written in `docs/plans/engine-api.md`: tests for every documented failure, torture and fuzz coverage, ASan and TSan clean, documented, used by one real game or kit; promotion is one diff removing `ENG_BETA`
- [ ] today's functions tagged: all beta until promoted family by family toward 1.0

## Not in scope
Promoting anything; that is each family's own work.
