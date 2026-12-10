---
status: as-built
contract: pack-format
kind: data
state: provisional
owner: src/core/content
header: src/core/content/pack_format.h
implementations:
  - real: src/core/content/pack_reader.h
  - real: src/tools/packaging/pack_writer.h
  - null: none
tests:
  - tests/pack_test.cpp
  - tests/content_mount_test.cpp
  - tests/fuzz_pack_test.cpp
covers:
  - src/core/content/pack_format.h
  - src/core/content/pack_reader.cpp
  - src/tools/packaging/pack_writer.cpp
verified: 2026-12-10
---

# pack-format: a shipped game's cooked content (WO-128)

A **pack** (`.epak`, in `<content>/packs/`) holds cooked files keyed by their
root-relative path (`.cache/meshs/<id>.cooked`). `engine_build` writes them;
the player mounts them at boot (`src/core/content/info.md`).

```
[Header 64 B] [blob] [pad] [blob] ... [strings] [Entry × count]
```

- Little-endian. Entries are sorted by path in byte order, so lookup is a
  binary search and two writes of the same files are the same bytes.
- Format v2. A blob is zstd only when that saves 1/32 of it, else raw. A
  `Stream` entry (audio) is always raw, followed by one XXH64 per 64 KiB block
  of it (`storedSize` = raw + 8 per block). A raw blob of 64 KiB or more starts on 16 KiB (it can
  be mapped); others on 16 bytes.
- `hash`: XXH64 (seed 0) of the raw bytes, checked on every read. A range read checks each block it touches against its block hash, once per block: a range costs its blocks, never the whole entry.
  `tocHash` covers the strings and entries, checked at mount.
- Keys pass `pack::validKey` (non-empty `/` segments, none `.` or `..`, no `\`
  or NUL), shared by writer and reader.
- One `level-<scene>` pack per scene for files only it uses; everything else
  in `shared` (`pkg::planPacks`).

## Nothing
No null. With no `packs/` folder nothing is mounted and every read is the disk.

## Ownership
A `PackReader` keeps its file open while mounted; a `Located` is valid until
the mount is cleared.

## Threading
Mount once at boot, before any loader; then read from any thread. Each pack
has one file handle: a seek and its read happen under that pack's lock, so
reads of one pack take turns. Decompressing and hashing happen outside it.

## Timing
Mounting reads and checks every table, synchronously. A read is synchronous
and decompresses the whole entry; `readRange` is for `Stream` entries and reads (and, the first time, hashes) only the 64 KiB blocks the range covers.

## Errors
- **At mount** (`mountRoot` false, nothing mounted, the reason named): bad
  magic or version, a table outside the file, a `tocHash` mismatch, an invalid,
  unsorted or repeated key, an unknown codec, a `Stream` entry not raw, too
  many entries, an entry too large, or two packs holding one path. The game
  refuses to open its project rather than half-load.
- **At read** (false, with a reason): raw bytes that do not match `hash`, or
  that do not decompress to `rawSize`; a range (-1) over a block that does not
  match its block hash, then every range touching that block.
