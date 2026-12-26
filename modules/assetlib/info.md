---
status: as-built
tier: hardened
verified: 2026-12-26
parses-external-input: true
covers:
  - modules/assetlib/
tests:
  - tests/cook_infra_test.cpp
  - tests/fuzz_ddc_manifest_test.cpp
  - tests/fuzz_mesh_loader_test.cpp
  - tests/fuzz_scene_loader_test.cpp  # loadScene, hostile bytes
  - tests/cook_hardening_test.cpp   # result framing, DDC GC, schema versioning
  - tests/cook_deps_test.cpp        # declared inputs must move the cook key
  - tests/fuzz_cook_result_test.cpp # the worker's result file, mutated
  - tests/assetlib_log_test.cpp     # messages reach the engine's log
---
# assetlib

## Purpose
Standalone asset-database module: SQLite-backed asset registry (UUIDs,
content hashes, cook state), the cook pipeline, dependency tracking, and file
watching. Built as its own CMake library — it has no dependency on the engine
and already follows the include/src public-header split the rest of the SDK
is moving toward.

## The scan does not throw (BUG-0118)
`AssetRegistry::scan` walks with `increment(ec)`. The range-for it had used
calls the throwing `++`, so a symlink loop, an unreadable entry, or a path past
PATH_MAX anywhere under the root threw out of scan(), and engine_cook, the player
and the editor all failed to open the project. Entries that cannot be statted
are logged and skipped. A walk that stops on an error commits what it saw and
does NOT sweep for Missing: it has not seen everything, so it cannot say what is
gone. Pinned by `tests/data_bad_input_test.cpp`.

A folder it cannot open is logged and its assets keep their records; a file it
cannot read is recorded, and its cook fails by name ("cannot read
assets/x.png: Permission denied"), once (WO-117).

## Saying what went wrong (WO-117)
- Logs go to a sink the host sets (`assetlib/log.h`); the engine's,
  `engine::routeAssetLibLog`, writes into elog under the same tag and filter.
- A cooker that cannot read its settings returns
  `SettingsFingerprint::failed(why)`, and the asset fails by name.
- A worker's result file is accepted only as `cookresult::write` writes it.
- Manifest member names refuse device names (`assetlib/file_names.h`, shared
  with script paths) and names Windows would shorten.
- A Ready output whose files are not what was cooked (a member missing, or not
  its DDC blob's size: `ddcRecordDamaged`) is stale, so a truncated mesh or a
  deleted .ctex is restored, not trusted (WO-107). A stat per member.

## Where the readers get their bytes (WO-128)
Every cooked-format reader reads its whole file through `assetlib::readFile`
(`assetlib/file_io.h`) and parses from memory. With no reader installed that
is the disk; the engine installs `content::mount()` at boot, so a shipped game
reads the same formats out of its packs. The reader is set once before any read.

## Concurrency Model
WAL mode: exactly one writer connection (the cook thread / CLI) plus any
number of read connections (main thread, panels). Never share one connection
across threads.

## Schema versioning
`PRAGMA user_version` (`kSchemaVersion`). The additive-ALTER migration list is
idempotent — each statement is its own `exec`, so one failing cannot skip the
next — but only the exact `duplicate column name` failure is benign; anything
else is a real error and `open()` now FAILS on it rather than handing back a
registry that silently drops writes. A database whose `user_version` exceeds this
build's is refused outright: a newer engine may have added columns this build
cannot see, and writing would discard them on every `update()`. That matters
specifically when a cache is shared between machines on different builds.

## Consumers
An asset's UUID is in `<file>.asset` beside it, committed with it (WO-144, DR-0049); the database is a
cache of the sidecars. `scan()` writes a sidecar where there is none (a new asset's uuid derived from its
project-relative path, BLAKE3, RFC 9562 version 8; an older cache's as it is), lets a sidecar that differs
from the cache win, gives a copied pair's copy its own, and reports orphaned and malformed sidecars
without touching them; never for an asset outside the project (`../`, or a full path when it is on
another Windows drive): the engine's own are committed
(`scripts/asset_sidecars.py`). `asset_identity_test`, `asset_clone_proof`.
Paths it stores (`sourcePath`, `cookedPath`) are written with `/` on every OS: a cooked scene copies
`cookedPath`, and Windows' `\` made its scenes differ from every other machine's (WO-157).

- Engine runtime: read connection opened in `EngineRuntime::init`, closed in `shutdown()`.
  `open()` closes a connection already open; `close()` finalizes any statement left
  open first, or SQLite keeps the file (Windows then cannot delete `.cache`, WO-157).
- `CookService` (`src/io`): write connection on the cook thread.
- `engine_cook` CLI: synchronous one-shot cook.
