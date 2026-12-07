---
status: plan
id: WO-130
title: Linux target — built in the sniper container, a portable .tar.gz
program: portability
priority: P3
size: M
state: todo
depends: [WO-127, WO-128]
touches:
  - src/tools/packaging/
  - src/tools/packaging/platforms/linux.platform.json
  - docker/
source: owner 2026-12-07; linux.platform.json's rules
---
## Why
A Linux game runs only on systems whose glibc is at least the one it was built against. Built on the farm's Debian, it runs there and nowhere older; nothing checks it.

## Status, 2026-12-07
Written, not yet run on Linux (rpath, `lib/`, `tar.gz`, glibc and rpath checks, the sniper docker wrapper). The sniper digest in `linux.platform.json` is empty, so preflight refuses `steam` until it is pinned.

## Done when
- [ ] the shipping tree builds inside the Steam Linux Runtime 3.0 (sniper) SDK container, pinned by digest
- [ ] `flat-folder` with `lib/` and `$ORIGIN/lib` as the rpath; `tar.gz`
- [ ] verify: the highest `GLIBC_` symbol version at or below the profile's floor, and a mutation built on the host fails it; the game runs from another folder for 120 headless frames
- [x] user data under the XDG directories (`content_mount_test`)
