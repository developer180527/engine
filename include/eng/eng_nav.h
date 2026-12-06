/* UNSTABLE (0.x): see eng_base.h.
 *
 * eng_nav.h: paths over the world's navigation mesh, for agents that walk
 * around what is in the way.
 *
 * A scene baked in the editor (Edit > Bake Navigation) carries its mesh, and a
 * simulation starts with it: engNavReady is true with no engNavBuild. With no
 * navigation mesh (none baked, or a host without one) there is no path:
 * engNavReady is false, a path has no points, and a point does not project.
 * Steer straight at the target then. The paths are asked while a simulation
 * runs; a point far off the mesh, or not a number, has none. */
#ifndef ENG_NAV_H
#define ENG_NAV_H
#include "eng_base.h"

ENG_EXTERN_C_BEGIN

/* How the mesh is baked, for the agents that walk it. Grows at the end;
 * struct_size = sizeof(EngNavBuildDesc). NULL: the defaults, a person at
 * metric scale (radius 0.3, height 1.8, climb 0.4, slope 45, cell 0.3). */
typedef struct EngNavBuildDesc {
    uint32_t struct_size;
    float agent_radius;     /* walkable ground is kept this far from walls; more than 0 */
    float agent_height;     /* headroom an agent needs; more than 0 */
    float agent_max_climb;  /* the highest step it walks up; 0 or more */
    float agent_max_slope;  /* steepest walkable ground, degrees; more than 0, less than 90 */
    float cell_size;        /* the ground's sampling, metres; more than 0 (smaller: finer, slower) */
} EngNavBuildDesc;

/* Bakes the world's navigation mesh from its static bodies, as physics makes
 * them (a body fitting its mesh is sized first), sensors left out: a box as
 * itself, a sphere or capsule as the box around it. Replaces the mesh there
 * was, the scene's included; call it again
 * when the static world changes. Takes a while for a large world: once, when
 * a level is built. ENG_ERROR_NOT_FOUND with no static body;
 * ENG_ERROR_REFUSED when nothing was walkable (the log says why); either
 * leaves no mesh. ENG_ERROR_INVALID_ARGUMENT for a value out of range. */
ENG_API EngResult engNavBuild(EngWorld* world, const EngNavBuildDesc* desc);

/* A navigation mesh is there to ask. */
ENG_API EngBool engNavReady(EngWorld* world);

/* A walkable path from `from` to `to`, as waypoints in world space: points[0]
 * is `from` on the mesh, the last the reachable point nearest `to`. Writes at
 * most `capacity` points, and *out_count how many it wrote; 0 is no path. A
 * path longer than `capacity` stops at `capacity` points: ask again from
 * there. */
ENG_API EngResult engNavFindPath(EngWorld* world, EngVec3 from, EngVec3 to, EngVec3* points, uint32_t capacity,
                                 uint32_t* out_count);

/* The point on the mesh nearest `point`, to snap a target onto walkable
 * ground. ENG_ERROR_NOT_FOUND when none is near (or there is no mesh). */
ENG_API EngResult engNavProject(EngWorld* world, EngVec3 point, EngVec3* out);

ENG_EXTERN_C_END
#endif /* ENG_NAV_H */
