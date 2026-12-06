---
status: decided
id: DR-0045
title: The editor's UI is libgui only; ImGui is deprecated, and no new editor UI is written in it
date: 2026-12-06
source:
  - docs/work/WO-126-editor-builds-a-game-area.md
---

## Decided
The owner, 2026-12-06, at the start of WO-126: the editor's UI is built in
libgui only. ImGui (and ImGuizmo) is deprecated from today. The ImGui editor
keeps working until WO-105 makes libgui the default and WO-106 removes it, but
nothing new is built in it: a new panel, tool or inspector field is libgui's.
WO-126's editor steps (laying out, prefabs, triggers and links, navigation,
Play from here) are built on the libgui editor, so they follow WO-105's dock,
inspector, hierarchy, scene view and gizmo.

## Rejected
- **Building WO-126 on ImGui and porting it with WO-105**: every tool written
  twice, and the ImGui copy is the one deleted.
- **Both UIs kept as equals**: two editors drift; the one not used rots.

## Why
libgui was already chosen to replace ImGui (WO-105, WO-106), and game UI is
libgui (WO-067): one UI library for the editor and the games, drawn by the
engine's renderer. The level-building tools are the editor's largest new UI,
and writing them in a library being removed is work thrown away.

## What would reverse it
libgui failing a parity item of WO-105 that cannot be fixed in libgui (a
widget or input path it cannot do), written in WO-105 with the reason.
