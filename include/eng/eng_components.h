/* UNSTABLE (0.x): see eng_base.h.
 *
 * eng_components.h: the engine's own components that a world exposes as bytes.
 *
 * Find one by name with engFindComponent and use it like any component:
 *
 *   "core.Transform"            EngTransform (eng_base.h): relative to the
 *                               entity's parent, if it has one (eng_world.h)
 *   "core.Camera"               EngCamera
 *   "core.CharacterController"  EngCharacterController
 *   "core.CharacterState"       EngCharacterState (written by physics)
 *   "core.CollisionEvents"      EngCollisionEvents (written by physics)
 *   "core.Light"                EngLight
 *   "core.MeshRenderer"         EngMeshRenderer
 *   "core.RigidBody"            EngRigidBody
 *
 * Each struct is the engine component's exact bytes, checked field by field
 * where the engine is built. A later version may append fields, and a kit
 * built before keeps working (eng_world.h, "Sizes").
 *
 * The rules for every one of them:
 *   - a flag byte (uint8_t) is 0 or 1. engAddComponent and engSetComponent
 *     store any nonzero value as 1; through a query's WRITE column, write 0
 *     or 1 only.
 *   - an enum field outside its listed values is refused by engAddComponent
 *     and engSetComponent (ENG_ERROR_INVALID_ARGUMENT).
 *   - reserved bytes are ignored when written and undefined when read.
 *   - engAddComponent with NULL gives the values the editor gives a new one.
 *
 * An entity's name is not a component here: see engGetEntityName. */
#ifndef ENG_COMPONENTS_H
#define ENG_COMPONENTS_H
#include "eng_base.h"

ENG_EXTERN_C_BEGIN

/* ── core.Camera ── what a view renders from. 40 bytes. */
typedef uint32_t EngProjection;
enum { ENG_PROJECTION_PERSPECTIVE = 0, ENG_PROJECTION_ORTHOGRAPHIC = 1 };
typedef struct EngCamera {
    EngProjection projection;
    float fov_degrees;     /* vertical; perspective only. Default 60 */
    float ortho_size;      /* world units; orthographic only. Default 10 */
    float near_plane;      /* default 0.1 */
    float far_plane;       /* default 1000 */
    float clear_color[4];  /* RGBA, linear */
    uint8_t is_primary;    /* the game view renders from the primary camera */
    uint8_t reserved[3];
} EngCamera;

/* ── core.CharacterController ── a capsule moved by the physics provider's
 * character group. The pose lives in core.Transform: the render origin, which
 * is foot_offset above the capsule's feet. What you set; what physics finds is
 * core.CharacterState. 28 bytes. */
typedef struct EngCharacterController {
    float radius;             /* default 0.3 */
    float height;             /* the whole capsule, both caps included. Default 1.8 */
    float max_slope_degrees;  /* the steepest walkable slope. Default 45 */
    float step_height;        /* the highest stair it climbs. Default 0.3 */
    float mass;               /* used when it pushes dynamic bodies. Default 70 */
    float gravity_scale;      /* times the world's gravity. Default 1 */
    float foot_offset;        /* render origin above the feet. Default 0 */
} EngCharacterController;

/* ── core.CharacterState ── what the last physics step found about a
 * character. Physics adds it at a character's first step. Never saved.
 * Read-only: a WRITE or WRITE_MARKED query term, engAddComponent,
 * engSetComponent and engRemoveComponent on it are ENG_ERROR_REFUSED.
 * 4 bytes. */
typedef struct EngCharacterState {
    uint8_t grounded;         /* it stands on something */
    uint8_t reserved[3];
} EngCharacterState;

/* ── core.CollisionEvents ── which of the last physics step's contacts are
 * this entity's (eng_physics.h): records first .. first + entered + exited of
 * engGetContacts. Physics adds it at an entity's first contact and keeps it,
 * zeroing the counts on a step with none. Never saved. Read-only, as
 * core.CharacterState: every write is ENG_ERROR_REFUSED. 24 bytes. */
typedef struct EngCollisionEvents {
    uint64_t tick;      /* the simulation step the counts are from */
    uint32_t first;     /* meaningless when both counts are zero */
    uint32_t entered;   /* records that began */
    uint32_t exited;    /* records that ended */
    uint32_t reserved;
} EngCollisionEvents;

/* ── core.Light ── 40 bytes. */
typedef uint32_t EngLightType;
enum { ENG_LIGHT_DIRECTIONAL = 0, ENG_LIGHT_POINT = 1, ENG_LIGHT_SPOT = 2 };
typedef struct EngLight {
    EngLightType type;
    EngVec3 color;              /* linear RGB; times the temperature's colour when use_temperature */
    float intensity;            /* default 3 */
    float range;                /* point and spot falloff, world units. Default 15 */
    float spot_inner_degrees;   /* half-angle. Default 25 */
    float spot_outer_degrees;   /* half-angle. Default 35 */
    uint8_t cast_shadows;
    uint8_t use_temperature;
    uint8_t reserved[2];
    float temperature_kelvin;   /* 1500 to 15000. Default 6500 */
} EngLight;

/* ── core.MeshRenderer ── draws a mesh at the entity's Transform. 8 bytes.
 * Handles are the engine's asset registries' ids; 0 is none. Get a mesh from
 * engGetPrimitiveMesh, or copy one from an entity that has it. */
typedef struct EngMeshRenderer {
    uint32_t mesh;
    uint32_t material_override;  /* 0: the mesh's own material */
} EngMeshRenderer;

/* The engine's built-in meshes: a unit cube (-1 to 1), a unit plane on XZ
 * (-0.5 to 0.5, facing +Y) and a unit sphere (radius 1). Scale them with the
 * entity's Transform. */
typedef uint32_t EngPrimitive;
enum { ENG_PRIMITIVE_CUBE = 0, ENG_PRIMITIVE_PLANE = 1, ENG_PRIMITIVE_SPHERE = 2 };
/* The mesh handle of a built-in mesh, for EngMeshRenderer.mesh. The same for
 * the engine's life, headless too: there it draws nothing but has its bounds
 * (a body that fits its mesh is the same size). */
ENG_API EngResult engGetPrimitiveMesh(EngWorld* world, EngPrimitive primitive, uint32_t* out_mesh);

/* A material by the name authored in its .material file ("zombie_sickly"),
 * for EngMeshRenderer.material_override. Loaded once and shared: asking again
 * gives the same handle. ENG_ERROR_NOT_FOUND when the project has no such
 * material; ENG_ERROR_UNSUPPORTED with no simulation running in this world. */
ENG_API EngResult engLoadMaterial(EngWorld* world, const char* name, uint32_t* out_material);

/* A material made in code, on the engine's standard shader: no project, no
 * file, headless too. Grows at the end; struct_size = sizeof(EngMaterialDesc).
 * base_color: linear RGB, each 0 or more (more than 1 glows brighter than it
 * is lit). roughness and metallic: 0 to 1. */
typedef struct EngMaterialDesc {
    uint32_t struct_size;
    EngVec3 base_color;
    float roughness;
    float metallic;
} EngMaterialDesc;
/* A new material from desc, for EngMeshRenderer.material_override. Each call
 * makes another: make one per look and share it. Release it with
 * engUnloadMaterial (eng_assets.h). A scene saves a material by its authored
 * name, and a made one has none: it is not saved. ENG_ERROR_INVALID_ARGUMENT
 * for a value out of range or not finite; ENG_ERROR_REFUSED when the engine
 * holds as many materials as a draw can tell apart. */
ENG_API EngResult engCreateMaterial(EngWorld* world, const EngMaterialDesc* desc, uint32_t* out_material);

/* ── core.RigidBody ── a body the physics provider moves (dynamic), moves to
 * its Transform (kinematic) or never moves (static). An entity has this or a
 * core.CharacterController, not both. 56 bytes (44 before center was
 * appended: a 44-byte struct is still accepted, and leaves center as it is).
 *
 * fit_to_mesh (1 in a new one, engAddComponent with NULL): when the body is
 * made, its shape is sized from the entity's own mesh (core.MeshRenderer), as
 * a box the mesh's bounds, a sphere that holds them, or an upright capsule as
 * wide as its widest side, and half_extent, radius, half_height and center
 * are written with what was found. 0, or no mesh: the sizes as set. A
 * zero-filled struct is 0. Sizes are in the entity's scale.
 *
 * sensor (0 in a new one): a trigger volume. Nothing collides with it or is
 * pushed by it; each body or character that comes to overlap it, and each
 * that stops, is a contact record (engGetContacts, eng_physics.h) with kind
 * ENG_CONTACT_BEGAN or ENG_CONTACT_ENDED, point the other's position and
 * normal and speed 0. A sensor's own motion is as its body_type says. */
typedef uint32_t EngBodyType;
enum { ENG_BODY_STATIC = 0, ENG_BODY_KINEMATIC = 1, ENG_BODY_DYNAMIC = 2 };
typedef uint32_t EngBodyShape;
enum { ENG_SHAPE_BOX = 0, ENG_SHAPE_SPHERE = 1, ENG_SHAPE_CAPSULE = 2 };
typedef struct EngRigidBody {
    EngBodyType body_type;   /* default ENG_BODY_DYNAMIC */
    EngBodyShape shape;      /* default ENG_SHAPE_BOX */
    float mass;              /* default 1 */
    float restitution;       /* default 0.3 */
    float friction;          /* default 0.6 */
    uint8_t use_gravity;     /* default 1 */
    uint8_t fit_to_mesh;     /* default 1: see above */
    uint8_t sensor;          /* default 0: see above */
    uint8_t reserved;
    EngVec3 half_extent;     /* box; default 0.5 each */
    float radius;            /* sphere and capsule; default 0.5 */
    float half_height;       /* capsule, the cylinder's half; default 0.5 */
    EngVec3 center;          /* the shape's middle from the origin; default 0 */
} EngRigidBody;

ENG_EXTERN_C_END
#endif /* ENG_COMPONENTS_H */
