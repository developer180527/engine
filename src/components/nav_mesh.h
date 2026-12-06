#pragma once
// ── NavMesh — a scene's navigation mesh, baked and kept with it (WO-125) ────
// One per scene, on an entity of its own ("Navigation"). The editor bakes it
// from the scene's static bodies (Edit > Bake Navigation, editor/core/
// nav_tools.h) and the mesh is saved, cooked and loaded with the scene like
// any component. When a simulation starts, the runtime loads it as the
// world's navigation mesh (EngineRuntime::loadNavMesh), so a game's paths
// need no bake of their own. engNavBuild still replaces it at run time.
//
// The mesh is Detour's tile data, as base64, read from a file: the runtime
// checks every count and index in it before Detour sees it (nav_service.cpp).
#include <cstdint>
#include <string>

struct NavMesh {
    // The agents that walk it: as EngNavBuildDesc (eng_nav.h).
    float agentRadius   = 0.30f;   // walkable ground is kept this far from walls
    float agentHeight   = 1.80f;   // headroom an agent needs
    float agentMaxClimb = 0.40f;   // the highest step it walks up
    float agentMaxSlope = 45.0f;   // steepest walkable ground, degrees
    float cellSize      = 0.30f;   // the ground's sampling, metres
    // What the bake made: empty until baked.
    std::string mesh;              // Detour tile data, base64
    uint64_t sourceHash = 0;       // the static bodies and settings it was baked from (navbake::sourceHash)
    int32_t  polygons   = 0;       // how many, for the inspector and the log
};
