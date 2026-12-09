---
status: plan
id: WO-154
title: Cooked files carry a checksum, checked on load — scenes, meshes, textures and shaders
program: process
priority: P2
size: M
state: todo
depends: []
touches:
  - modules/assetlib/include/assetlib/scene_asset.h
  - modules/assetlib/include/assetlib/mesh_asset.h
  - modules/assetlib/include/assetlib/texture_asset.h
  - modules/assetlib/include/assetlib/shader_asset.h
  - modules/assetlib/src/formats/
  - tests/cooked_format/
source: WO-107's integrity item, split out 2026-12-10: a change to four on-disk formats and the Rust reader, not a refusal
---
## Why
A flipped bit in a cooked file is refused today only when it lands in a header field. Elsewhere it loads: a mesh with a wrong vertex, a texture with wrong pixels, and a flipped .cshader reaches the Metal compiler, where bgfx aborts ("Failed to create Vertex shader") on every build. Meshes digest only their two opaque ozz blobs (v6, BUG-0046). WO-107 made the cook notice a truncated or deleted output (sizes against the DDC's blobs); a same-size flip needs a checksum.

## Done when
- [ ] ENCS scenes, HSEM meshes, .ctex textures and .cshader shaders each carry a checksum over their payload, written by the cook and checked on load; a mismatch refuses the file by name, as a wrong magic does
- [ ] XXH64 (vendored with zstd, `ZSTD_XXH64`), not FNV-1a: a load hashes every byte, and FNV-1a runs a byte at a time; the cost on the largest sample mesh, measured in build-inst, is recorded here
- [ ] a format version bump each, and each cooker's version bump, so cached files re-key; `tests/cooked_format` reads the new layouts
- [ ] a flipped payload byte in each format is refused, each check removed in turn fails a test

## Contract
Nothing outside the formats: what loads today loads after a recook, and what is refused is named.

## Log
- 2026-12-10: split out of WO-107. The scene header has 8 spare bytes for the digest; the mesh and texture headers do not (a trailing digest, or a header grown with the version bump). Every reader already has its whole file in memory (`assetlib::readFile`, WO-128), so the check is one pass over bytes already read.
