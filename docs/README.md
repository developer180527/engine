---
status: reference
---
# Documentation

**New here? Read [START.md](START.md).** It is the only page you need to begin.

| Question | Page |
|---|---|
| How do I use the engine? | [START.md](START.md) |
| What is it made of? | [ARCHITECTURE.md](../ARCHITECTURE.md) |
| What is true right now? | [ENGINE_STATUS.md](../ENGINE_STATUS.md) (generated) |
| What is next? | [work/BOARD.md](work/BOARD.md) (generated), or `python3 scripts/work_orders.py brief` |
| Why that order? | [process/roadmap.md](process/roadmap.md) |
| Why is this built this way? | [process/decisions/](process/decisions/README.md) |
| What may two parts expect of each other? | [contracts/](contracts/README.md) |
| What is wrong and not fixed? | [process/open-questions.md](process/open-questions.md) |
| What broke before? | [process/bugs/FIXED.md](process/bugs/FIXED.md) |
| What do the tests run? | [process/coverage.md](process/coverage.md) |
| How does this folder of code work? | the `info.md` beside the code |

## Keeping it small

1. **One place for each fact.** The headers describe the API. The code describes
   how it works. A page holds only what neither can: rules, reasons, and what
   breaks if you get it wrong.
2. **Finished work leaves.** A done work order becomes a line in
   [work/DONE.md](work/DONE.md) (`python3 scripts/work_orders.py archive`). A fixed
   bug becomes a line in [bugs/FIXED.md](process/bugs/FIXED.md). A finished plan is
   deleted, once its rules are in a contract, a decision or an `info.md`.
3. **There is a limit.** `engine_doctor.py check` fails when the docs go over
   their line limit, or one page does (`DOC_LIMIT`, `PAGE_LIMIT`). Make room;
   do not raise the limit.

The checks run with `python3 scripts/engine_doctor.py check` and `ctest -L docs`.
The rules are in [engineering-standards.md](process/engineering-standards.md).

## Old pages

On 2026-12-04 the docs were cut from 39,000 lines. The old ones are all in git,
at commit `ca2179f`. Comments in the code still name some of them. To read one:

```bash
git show ca2179f:docs/plans/engine-api.md
```

To find one by a word:

```bash
git grep -l "palette" ca2179f -- "*.md"
```

A page removed later is found with `git log --diff-filter=D -- <path>`.
