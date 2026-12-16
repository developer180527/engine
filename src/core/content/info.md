---
status: as-built
tier: working
verified: 2026-12-16
parses-external-input: true
covers:
  - src/core/content/
tests:
  - tests/pack_test.cpp
  - tests/content_mount_test.cpp
  - tests/fuzz_pack_test.cpp
  - tests/eng_user_data_dir_test.cpp
---
# core/content: where a game's bytes come from, and where it writes (WO-128)

**The mount.** Every runtime read of project content goes through
`content::mount()`. The engine builds absolute paths as it always has; the
mount answers one from a pack when a pack holds that root-relative path, and
from the disk otherwise. A development project has no `packs/`, so it reads as
before. A shipped game's root is `Contents/Resources` in a Mac bundle and
`content/` beside the executable elsewhere, found from the executable, never
the working folder (Finder starts a game in `/`). `EngineRuntime::openProject`
and `engCreateEngine` mount it before any loader runs, and
`installAssetlibReader()` routes assetlib's readers (`assetlib/file_io.h`)
through it. Each holds a `MountHold`; the last released closes the packs (BUG-0304). Audio streams packed entries in place (`locate`, `readRange`).
The file format, threading and errors: `docs/contracts/pack-format.md`.

**The user folder.** `userFolder()` is where a game writes saves, settings,
logs and caches, never inside the package (a signed Mac app is sealed):

| | folder |
|---|---|
| development (no packs) | `<project>/.cache/user` |
| macOS | `~/Library/Application Support/<appId>` |
| Windows | `%LOCALAPPDATA%\<company>\<name>` |
| Linux | `${XDG_DATA_HOME:-~/.local/share}/<appId>` |

The names come from `project.json`'s `"build"` block, written resolved by
`engine_build`, each segment sanitized. Games get it from `engGetUserDataDir`
(Lua `eng.getUserDataDir()`), which creates it (`eng_user_data_dir_test`).
`content_mount_test` covers mounting, damage and loose reads;
`engine_build`'s `bundle-unchanged-after-run` proves a run writes nothing in
the package.
