---
status: as-built
verified: 2026-12-17
covers:
  - scripts/coverage.py
---
# Coverage: what the tests run

```bash
cmake -B <dir> -G Ninja -DCMAKE_BUILD_TYPE=Debug -DENGINE_COVERAGE=ON -DCMAKE_CXX_FLAGS_DEBUG=-g0 -DCMAKE_C_FLAGS_DEBUG=-g0 && cmake --build <dir>
python3 scripts/coverage.py <dir>        # --label <l> (unit), --no-run
```
`<dir>/coverage/summary.md` is lines and functions per folder of `src/` and
`include/eng`, least covered first; `html/index.html` is file by file. A failed
test does not stop it. `-g0`: debug info is most of a build's size, and coverage
needs none. CI runs it on Linux x64 Clang nightly and on demand (job
`coverage`, artifact `coverage-html`); it reports, it does not gate (WO-159).
