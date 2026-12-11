---
status: decided
id: DR-0041
title: A kit built against 1.0 works on every later release, major ones too
date: 2026-12-04
source:
  - archive:docs/plans/engine-api.md
---

## Decided
> Amended 2026-12-11 by DR-0046: this applies from the first public 1.0, which waits for 3 to 5 shipped games.

The owner, 2026-12-04: copy SQLite and Linux. From 1.0:

- A public function, struct field or enum value is never removed and never
  changes meaning, not even in a major version. A better one gets a new name
  beside it. A major version is big new features, not a break.
- Breaking a working kit is the engine's bug, even when the kit did something odd.
- The public API stays small. Everything behind it is private and changes freely.
- When a call must behave differently, a kit built before keeps the old
  behaviour: the engine knows the version each kit was built for.
- Kits and programs built at each release are kept and run on every later one.

A compiled kit is tied to its kind of system (macOS arm64, Windows x64); its
source is not. At 0.x nothing is promised yet.

## Rejected
- Dropping the old major's functions after one more major version, as the plan
  said. A kit then works only for some years.
- Several versions of one function under the same name (glibc). A new name says
  the same thing, works on every system, and can be read in the code.

## Why
A kit is code written once against the API. It is worth writing only if it keeps
working. We control the API, so this is our choice; SQLite and Linux show that
it can be kept.

## What would reverse it
Nothing for what 1.0 ships. A platform that stops running old binaries ends the
compiled kit there, not the source.
