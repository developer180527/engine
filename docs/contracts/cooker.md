---
status: as-built
contract: cooker
kind: interface
state: provisional
owner: modules/assetlib
header: modules/assetlib/include/assetlib/cooker.h
implementations:
  - real: src/assets/cookers/texture/texture_cooker.h
  - real: src/assets/cookers/mesh/mesh_cooker.h
  - real: src/assets/cookers/material/material_cooker.h
  - real: src/assets/cookers/shader/shader_cooker.h
tests:
  - tests/cooker_test.cpp
  - tests/cook_hardening_test.cpp
  - tests/texture_format_test.cpp
covers:
  - modules/assetlib/include/assetlib/cooker.h
verified: 2026-12-09
---

# cooker — source assets to runtime formats

`assetlib::ICooker`: one per asset type, run by the cook pipeline, keyed by a
fingerprint so a change in the cooker's inputs or version re-cooks.

## Nothing
Not yet written.

## Ownership
Not yet written.

## Threading
Not yet written.

## Timing
Not yet written.

## Errors
A cook returns `CookResult{success=false, error}` with a human-readable reason;
`skipped` means "not this cooker's type", and `cancelled` means host shutdown,
never a verdict on the asset.

**Settings a cooker cannot read fail the asset before the cook**:
`settingsFingerprint` returns `SettingsFingerprint::failed(why)`, and the record
is Failed, "cannot cook <source>: <why>", said once (an unreadable source:
"cannot read <source>: <reason>"). It cooks again once that changes (WO-117).

**A feature in the source that the cooked format cannot carry is a refusal that
names what was lost, never a success.** A cooked asset that silently lacks part
of its source is worse than no asset: nothing downstream can tell. The rule
now lives in the import front ends' `Dropped` list (`Wrong` refuses the cook):
see `docs/contracts/import-frontend.md`. Its first case, a skinned glTF
(WO-002), is no longer a loss: WO-014 cooks glTF skins. The one sanctioned exception is a loss
that leaves the asset *correct but less*: node animations on a static glTF mesh
cook as the static mesh and are reported in the cook log.
