---
status: decided
id: DR-0043
title: The build does not fuse a*b + c into one FMA, on any compiler, so a cook gives the same bytes on every machine
date: 2026-12-04
source:
  - docs/work/WO-118-two-machines-cook-the-same-bytes.md
---

## Decided
WO-118, 2026-12-04. The top-level `CMakeLists.txt` builds every C, C++ and
Objective-C target with `-ffp-contract=off` on Clang and GCC, before any
subdirectory, so the vendored importers and encoders get it too. MSVC's
default `/fp:precise` does not contract. `tests/fp_contract_test.cpp` fails if
a fused `a*b + c` reaches compiled code. Jolt and Recast keep their own flags;
neither reaches the cook cache.

Cost: on arm64 a fused instruction becomes two, runtime included. Not
measured as a frame-time change.

## Rejected
- **Keying the cook cache by architecture**: every arm64 and x86 machine
  would cook every asset separately, losing the shared cache's whole saving.
- **Off only for the cook libraries**: the cook links most of the engine, and
  a target left out is a difference nobody sees until a cache hit hands it out.

## Why
Clang fuses within an expression by default, GCC across expressions; arm64 has
FMA and baseline x86-64 does not. On this Mac every cooked mesh and texture of
the WO-118 corpus changed when fusing was turned off, so a shared cache was
handing arm64 bytes to x86 machines and the other way round.

## What would reverse it
A measured frame-time cost in a runtime loop the cook never runs. That file
can turn fusing back on for itself, with `scripts/cook_digest.py` showing no
cooked file moved.
