#pragma once
// ── DemoGrid — an entity of the engine's demo grid, not listed ───────────────
// The default scene (runtime_boot.cpp, buildDefaultScene) spawns a 3x3 grid of
// spinning primitive cubes so an empty project shows something. They are made
// by code each boot, so they are Made too (made.h: never saved, never copied
// into a Play snapshot); this tag is what keeps them out of the hierarchy.
//
// Before this tag the rule was "has a Spinner", which also dropped, on save,
// every entity a user gave a Spinner in the inspector, and made a
// scene's "spinner" key impossible to load (the fuzz scene's movers never
// moved). Spinner is now an ordinary saved component (core.Spinner).
struct DemoGrid {};
