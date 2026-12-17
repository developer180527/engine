---
status: decided
id: DR-0048
title: Editor tools for plugins are built now, as internal tooling; the plugin ecosystem stays parked
date: 2026-12-17
source:
  - docs/work/WO-137-editor-tools-for-plugins.md
---

## Decided
The owner, 2026-12-17: WO-137 is unparked. A kit's editor part gets its own windows, menu items, inspector sections,
gizmos and undoable edits (`eng_editor.h`), for the owner's own kits. It is 0.x, promised to no one outside (DR-0046
point 1, narrowed, not amended). WO-136 (package, install, lock) and third-party plugins wait for the first 1.0.

## Rejected
- **Wait for 1.0**: no generator in the editor through all the games meant to prove the engine.
- **Unpark WO-136 too**: packaging is for others' plugins; a kit named in `project.json` serves our own.

## Why
Levels are built in the editor, and tools make that quick; a kit's editor UI was five widgets on the kit table WO-123 deletes.

## What would reverse it
Code outside this repository depending on `eng_editor.h` before 1.0.
