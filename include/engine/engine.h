#pragma once
// ── DEPRECATED: use <eng/engine.h> ───────────────────────────────────────────
// This header is not a boundary: it includes the engine's private headers
// (runtime/runtime.h, flecs and the rest), so whatever includes it is built
// against the engine's insides and breaks when they move. The engine's one
// API is the C API in include/eng/ (DR-0028, DR-0046), with eng.hpp for C++.
// WO-156 removes this header, with no shim: the samples are already on
// <eng/engine.h> (WO-099 slice 13), and the engine's own tools are to include
// the private headers they use. Nothing new may include it
// (scripts/engine_audit.py, API-01); today's users are engine_host and
// scene_resave.
//
// ── Engine SDK (the old description) ─────────────────────────────────────────
// Single include to build a game:
//
//   #include <engine/engine.h>
//
//   int main() {
//       EngineRuntime engine;
//       if (!engine.init({})) return 1;        // window + project + assets
//       engine.startSimulation();              // boot = play (in-place)
//       engine.run([&](float dt) {
//           engine.tick(dt);                   // systems + sim + primary-
//       });                                    //   camera render to screen
//       engine.shutdown();
//   }
//
// Granular headers if you don't want everything:
//   <engine/components.h>  ECS components (Transform, Camera, Light, ...)
//   <engine/plugin.h>      IEnginePlugin + PluginRegistry
//   <engine/platform.h>    IPlatform implementations (SDL3, headless)
//   <engine/input.h>       action/axis input bindings
//   <engine/services.h>    AssetService + SceneService
//   <engine/render.h>      IRenderPipeline extension point
//
// It was once called the supported API surface. It is not: see above.

#include "runtime/runtime.h"
#include "runtime/camera_util.h"

#include "engine/platform.h"
#include "engine/plugin.h"
#include "engine/components.h"
