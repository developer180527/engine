---
status: plan
id: WO-140
title: modules/rhi retired — the empty RHI shell removed now that the engine uses librhi
program: renderer
priority: P3
size: S
state: todo
depends: []
touches:
  - modules/rhi
  - .github/workflows/ci.yml
  - scripts/engine_audit.py
  - tests/CMakeLists.txt
source: docs cleanup 2026-12-08 (its info.md and docs/rhi/ removed)
---
## Why
`modules/rhi` is a shell (a C header, tests, a sample, no backend) from before the RHI became librhi, its own repository, which WO-090 builds the engine against. Nothing uses the shell, so removing it waits on nothing, WO-090 included. Its docs are gone; its CI lane, the audit's RHI-02 rule and its tests still run against it.

## Done when
- [ ] `modules/rhi` deleted; the Vulkan CI lane moved to librhi's own repository or deleted, with the reason in this log
- [ ] RHI-02 guards the `<rhi/...>` include line instead (nothing outside the renderer includes it), which holds before and after WO-090 brings librhi in
- [ ] no reference to `modules/rhi` remains outside git history
