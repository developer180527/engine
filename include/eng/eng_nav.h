/* UNSTABLE (0.x): see eng_base.h.
 *
 * eng_nav.h: paths over the world's navigation mesh, for agents that walk
 * around what is in the way.
 *
 * With no navigation mesh (none baked, or a host without one) there is no
 * path: engNavReady is false, a path has no points, and a point does not
 * project. Steer straight at the target then. */
#ifndef ENG_NAV_H
#define ENG_NAV_H
#include "eng_base.h"

ENG_EXTERN_C_BEGIN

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
