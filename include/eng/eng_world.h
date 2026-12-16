/* UNSTABLE (0.x): see eng_base.h.
 *
 * eng_world.h: entities, components, queries, blobs, systems and the change
 * stream. flecs lives behind this and is named nowhere. A component is plain
 * bytes with a registered schema: no constructors, no pointers. Refer to
 * other entities by handle, and to variable-length bytes by blob. The design
 * is docs/plans/engine-api-draft/eng/eng_world.h; this header holds what is
 * implemented (WO-073). */
#ifndef ENG_WORLD_H
#define ENG_WORLD_H
#include "eng_base.h"
#include "eng_components.h"

ENG_EXTERN_C_BEGIN

/* This version has one world: the engine's simulation world, which lives as
 * long as the engine. engCreateWorld starts the engine headless if it has not
 * started, and a second engCreateWorld while one is held is
 * ENG_ERROR_UNSUPPORTED. engDestroyWorld releases the handle: the queries,
 * systems, change streams, UI panels and UI images made through it end, and
 * the world's entities (and their blobs) stay. */
typedef struct EngWorldDesc {
    uint32_t struct_size;
    uint32_t reserved;          /* must be zero */
    double fixed_step_seconds;  /* 0: 1/60, the only step this version runs */
} EngWorldDesc;
ENG_API EngResult engCreateWorld(EngEngine* engine, const EngWorldDesc* desc, EngWorld** out);
/* NULL does nothing. Its systems end with it; refused while a query iteration is open, or from
 * inside a system. */
ENG_API EngResult engDestroyWorld(EngWorld* world);

/* ── Entities ──
 * An EngEntity carries a generation: once the entity is destroyed its handle
 * is refused (ENG_ERROR_STALE_HANDLE) for ever. The generation is 16 bits; an
 * id at its last one is retired, not reused (DR-0042). An EngEntity names no
 * world: one from another world is not detected, so keep each world's
 * entities with that world. The
 * engine keeps components, systems and the like as entities too: changing or
 * destroying one of those is ENG_ERROR_REFUSED. An entity created while the
 * world simulates has its stable id (engGetEntityStableId) from birth, the
 * same on every replay, so commands (engCharMove's) can name it. */
ENG_API EngResult engCreateEntity(EngWorld* world, const char* name_or_null, EngEntity* out);
ENG_API EngResult engDestroyEntity(EngWorld* world, EngEntity entity);
ENG_API EngBool engIsEntityAlive(EngWorld* world, EngEntity entity);
/* A new entity with a copy of every component `source` has, values
 * included: a spawner's template. Not copied: its stable id (the copy gets
 * its own), its children, and its render interpolation, so it is drawn where
 * it is placed from the first frame. name_or_null names the copy; NULL keeps
 * the source's name. ENG_ERROR_REFUSED during a query's iteration (a system
 * that clones has no query of its own, and runs one after). */
ENG_API EngResult engCloneEntity(EngWorld* world, EngEntity source, const char* name_or_null, EngEntity* out);
/* The first entity with this name, or 0. A scan: for one-off lookups. */
ENG_API EngEntity engFindEntity(EngWorld* world, const char* name);
/* The entity's name, as the editor shows it and scenes save it. *out_length
 * is its length in bytes, without the terminator, whatever the capacity: up
 * to capacity - 1 bytes are copied and terminated, so a name was cut short
 * exactly when *out_length >= capacity. buffer may be NULL (capacity 0) to
 * ask for the length. An unnamed entity's name is "" (length 0). */
ENG_API EngResult engGetEntityName(EngWorld* world, EngEntity entity, char* buffer_or_null,
                                   uint32_t capacity, uint32_t* out_length);
/* NULL or "" removes the name. */
ENG_API EngResult engSetEntityName(EngWorld* world, EngEntity entity, const char* name_or_null);
/* A child's core.Transform is relative to its parent: it is drawn at the
 * parent's pose times its own, and moves with the parent. Parenting keeps the
 * numbers, not the place: a child given a parent (or freed of one) jumps,
 * unless its Transform is set to the pose relative to the new parent first.
 * Physics makes no body or character for a child (it would have two owners).
 * parent_or_0 = 0 clears the parent. A cycle, or a chain too deep, is refused. */
ENG_API EngResult engSetEntityParent(EngWorld* world, EngEntity child, EngEntity parent_or_0);
ENG_API EngEntity engGetEntityParent(EngWorld* world, EngEntity child);
/* Many entities' parents in one call, as engGetEntityParent each: parent i in
 * out_parents[i], 0 for none or for a child that is 0 or destroyed. Fails,
 * writing nothing, only for a bad world or array. */
ENG_API EngResult engGetEntityParents(EngWorld* world, const EngEntity* children, uint32_t count,
                                      EngEntity* out_parents);
/* What save files refer to. It survives sessions; an EngEntity does not.
 * id[1] is zero in this version (the stable id is 64 bits). */
ENG_API EngResult engGetEntityStableId(EngWorld* world, EngEntity entity, uint64_t out[2]);
/* A scan: for one-off lookups. */
ENG_API EngEntity engFindEntityByStableId(EngWorld* world, const uint64_t id[2]);

/* ── Component schemas ── */
typedef uint32_t EngFieldType;
enum {
    ENG_FIELD_BOOL32 = 0, ENG_FIELD_I32, ENG_FIELD_U32, ENG_FIELD_I64, ENG_FIELD_U64,
    ENG_FIELD_F32, ENG_FIELD_F64, ENG_FIELD_VEC3, ENG_FIELD_QUAT,
    ENG_FIELD_ENTITY,          /* an EngEntity; saved as the entity's stable id. The
                                  editor sets one by a hierarchy row dropped on it;
                                  a copy (duplicate, prefab) of what it names inside
                                  the copied tree names the copy (WO-126) */
    ENG_FIELD_ASSET,           /* not in this version: refused at registration */
    ENG_FIELD_FIXED_STRING,    /* count bytes of NUL-terminated UTF-8 */
    /* Appended, never reordered. */
    ENG_FIELD_U8, ENG_FIELD_I8, ENG_FIELD_U16, ENG_FIELD_I16,
    ENG_FIELD_VEC2, ENG_FIELD_VEC4, /* VEC4 also carries colours */
    ENG_FIELD_MAT4,                 /* 16 floats, column-major */
    /* An EngBlob: variable-length bytes the engine owns (a list of contacts, a
     * path, a spline's points). count must be 0 or 1. See "Blobs" below. */
    ENG_FIELD_BLOB
};
/* Passed as an array, so it can never grow. */
typedef struct EngFieldDesc {
    const char* name;
    EngFieldType type;
    uint32_t offset;
    uint32_t count;    /* 0 or 1: one value; otherwise an array of count values */
    uint32_t reserved; /* must be zero */
} EngFieldDesc;

/* EngComponentDesc.flags. An unknown bit is refused. */
enum {
    /* Runtime state, never saved with a scene: an AI's current plan, a
     * cooldown. Still simulation state (hashed, replayed); only not on disk. */
    ENG_COMPONENT_TRANSIENT = 1u << 0,
    /* A designer can add it to an entity in the editor (Add Component), with
     * its defaults, and edit its fields in the inspector. Listed there once
     * the kit has run in a Play. Not with ENG_COMPONENT_TRANSIENT: what is
     * never saved cannot be authored. */
    ENG_COMPONENT_EDITOR_ADDABLE = 1u << 1
};

typedef struct EngComponentDesc {
    uint32_t struct_size;
    uint32_t revision;  /* bump when the same bytes start to mean something else */
    const char* name;   /* namespaced: "apollo.Thruster". Saved under this name. */
    uint32_t size;      /* bytes, 1 to 16 MiB (16777216); larger is refused */
    uint32_t align;
    const EngFieldDesc* fields;
    uint32_t field_count;
    uint32_t flags;     /* ENG_COMPONENT_*; was reserved0 (zero), which is no flags */
    const void* defaults; /* size bytes used by engAddComponent; NULL: all zero */
    /* Not in this version: set, it is refused by name. Data saved under an
     * older revision is then not loaded, and the load says so. */
    EngResult (*migrate)(uint32_t from_revision, const void* old_bytes,
                         uint32_t old_size, void* new_bytes);
} EngComponentDesc;

/* The component is saved and loaded with scenes, field by field, under its
 * name. Registering again with an identical schema returns the same id. A
 * different layout or revision is ENG_ERROR_REFUSED, and the message names
 * both sides. A name the engine owns ("core.*") is refused: use
 * engFindComponent. */
ENG_API EngResult engRegisterComponent(EngWorld* world, const EngComponentDesc* desc,
                                       EngComponent* out);
/* A registered component, or an engine one this version exposes as bytes
 * (eng_components.h lists them: "core.Transform", "core.Camera", ...). 0 when
 * there is none, with the reason in engGetLastErrorMessage. */
ENG_API EngComponent engFindComponent(EngWorld* world, const char* name);

/* ── Sizes ──
 * Every call that passes a component's bytes says how many, the sizeof of your
 * struct. An engine component ("core.*") grows in later versions, only at its
 * end. The size you were built with keeps working: you read and write the
 * fields you know, and the rest keep their values (a new component's, their
 * defaults). Any other size is refused (ENG_ERROR_INVALID_ARGUMENT), a newer
 * kit's too. A kit's own component has one size. */

/* The component's size in bytes, in this engine. */
ENG_API EngResult engGetComponentSize(EngWorld* world, EngComponent component, uint32_t* out_size);
/* Whether calls with this size are accepted. */
ENG_API EngResult engCheckComponentSize(EngWorld* world, EngComponent component, uint32_t size);

/* ── One entity at a time: simple, copying, and seen by the change stream ──
 * engAddComponent with NULL gives the defaults (size is ignored). */
ENG_API EngResult engAddComponent(EngWorld* world, EngEntity entity, EngComponent component,
                                  const void* initial_or_null, uint32_t size);
ENG_API EngResult engRemoveComponent(EngWorld* world, EngEntity entity, EngComponent component);
ENG_API EngBool engHasComponent(EngWorld* world, EngEntity entity, EngComponent component);
ENG_API EngResult engGetComponent(EngWorld* world, EngEntity entity, EngComponent component,
                                  void* out, uint32_t size);
/* Many entities' copies of one component in one call, as engGetComponent
 * each: what a change stream told, read at once. `out` holds count * size
 * bytes, entity i's at out + i * size. One that is 0, destroyed or without
 * the component is not an error: its bytes are zeroed and found[i] is
 * ENG_FALSE (`found_or_null` may be NULL). The call fails, writing nothing,
 * only for a bad world, component, size or array. */
ENG_API EngResult engGetComponents(EngWorld* world, const EngEntity* entities, uint32_t count,
                                   EngComponent component, void* out, uint32_t size,
                                   EngBool* found_or_null);
ENG_API EngResult engSetComponent(EngWorld* world, EngEntity entity, EngComponent component,
                                  const void* bytes, uint32_t size);

/* ── Queries: thousands at a time, in place. The fast path for every language ── */
typedef uint32_t EngAccess;
enum {
    ENG_ACCESS_READ = 0,   /* column supplied, read-only */
    ENG_ACCESS_WRITE = 1,  /* column supplied; every row in it counts as changed */
    ENG_ACCESS_WITH = 2,   /* must have it; no column */
    ENG_ACCESS_WITHOUT = 3,/* must not have it; no column */
    /* Column supplied, writable, but only the rows passed to engMarkChanged
     * count as changed: physics writing only awake bodies' transforms must not
     * make the renderer re-upload every sleeping one. */
    ENG_ACCESS_WRITE_MARKED = 4
};
/* Passed as an array, so it can never grow. */
typedef struct EngQueryTerm {
    EngComponent component;
    EngAccess access;
    uint32_t size;        /* sizeof the struct you read the column as; 0 for WITH and WITHOUT */
    uint32_t reserved;    /* must be zero */
} EngQueryTerm;
/* EngQueryTerm t = ENG_TERM(transform, ENG_ACCESS_READ, EngTransform); */
#define ENG_TERM(component_, access_, Type) { (component_), (access_), (uint32_t)sizeof(Type), 0 }

typedef struct EngQueryDesc {
    uint32_t struct_size;
    uint32_t term_count;  /* 1 to 16 */
    const EngQueryTerm* terms;
} EngQueryDesc;
ENG_API EngResult engCreateQuery(EngWorld* world, const EngQueryDesc* desc, EngQuery* out);
/* ENG_ERROR_REFUSED (and kept) while you iterate it, or while a system runs
 * it. */
ENG_API EngResult engDestroyQuery(EngWorld* world, EngQuery query);

/* One run of rows stored together. columns[i] is an array of count values for
 * term i, each the term's size apart, or NULL for WITH and WITHOUT. (With an
 * older size it is a copy, and what you change is written back when the batch
 * ends.) All of it is valid only until the next
 * engQueryNext or engQueryEnd. In Python and JS these wrap straight into NumPy
 * arrays and typed arrays with no copy. */
typedef struct EngQueryBatch {
    uint32_t struct_size;  /* set by the caller */
    uint32_t count;
    const EngEntity* entities;
    void* const* columns;
} EngQueryBatch;

typedef struct EngQueryIter EngQueryIter;
/* Between Begin and End, adding or removing entities and components is queued
 * and applied at End. Every Begin needs its End, also after an early break:
 * one a system or a module's callback leaves open is ended for it, with an
 * error in the log. An iteration that has ended is refused. */
ENG_API EngResult engQueryBegin(EngWorld* world, EngQuery query, EngQueryIter** out);
ENG_API EngBool engQueryNext(EngQueryIter* iter, EngQueryBatch* out);
/* ENG_ERROR_STALE_HANDLE for one that has ended; ENG_ERROR_REFUSED for a
 * system's own, which the engine ends. */
ENG_API EngResult engQueryEnd(EngQueryIter* iter);
/* For an ENG_ACCESS_WRITE_MARKED term, rows [first, first + count) of the
 * current batch changed. Rows not marked are not reported. Refused, with
 * nothing marked: another kind of term, or rows outside the batch. */
ENG_API EngResult engMarkChanged(EngQueryIter* iter, uint32_t term, uint32_t first, uint32_t count);

/* ── Blobs: the bytes behind an ENG_FIELD_BLOB field ──
 * A blob field holds an EngBlob, or 0 for no bytes. The component stays plain
 * bytes; the blob is saved and loaded with the scene (base64 on disk), hashed
 * by its bytes, and freed with the field that holds it.
 *
 * Ownership. engCreateBlob makes a blob nobody holds yet. Storing its handle
 * in a blob field (engAddComponent, engSetComponent, or a WRITE column of a
 * query) gives it to that field. Storing a handle another field already holds
 * stores a COPY: the engine writes a new handle into the field, so two fields
 * never share bytes. A held blob is freed when its field stops holding it:
 * the field is set to another handle or 0, the component is removed, or the
 * entity is destroyed. A blob never stored is freed with the world.
 *
 * A stale handle (freed) is ENG_ERROR_STALE_HANDLE; a new blob never reuses
 * one. A blob is at most 16 MiB in this version. */
ENG_API EngResult engCreateBlob(EngWorld* world, const void* bytes_or_null, uint32_t size, EngBlob* out);
/* *out_bytes is valid until the blob is next set or freed; NULL when size is 0. */
ENG_API EngResult engGetBlob(EngWorld* world, EngBlob blob, const void** out_bytes, uint32_t* out_size);
/* Replaces the bytes, keeping the handle. Counts as a change of the component
 * that holds it. */
ENG_API EngResult engSetBlob(EngWorld* world, EngBlob blob, const void* bytes_or_null, uint32_t size);

/* ── Systems: your code in the engine's frame ──
 * A system runs only while the simulation runs (engStep starts it).
 *   FIXED_UPDATE  each simulation step, at 1/60 s, where kits' onUpdate runs:
 *                 before physics. The phase that writes simulation state.
 *                 A replay repeats it if it reads only the world and intents
 *                 (eng_input.h): not the device, the clock or a file.
 *   POST_PHYSICS  each simulation step, after physics: this step's contacts
 *                 (eng_physics.h) and where everything ended up. Simulation
 *                 state may be written, but the pose physics owns may not, and
 *                 a character cannot be steered: the step has moved it.
 *   UPDATE        once per frame, after the frame's steps, before any kit's
 *                 onFrame. delta_seconds is the frame's.
 *   LATE_UPDATE   once per frame after every kit's onFrame, just before
 *                 rendering reads the world.
 * Within a phase, systems run in the order they were created, moved only as
 * run_after requires. */
typedef uint32_t EngPhase;

/* Pausing: the simulation takes no step while paused. FIXED_UPDATE and
 * POST_PHYSICS systems, physics, animation and the simulation's clock stand
 * still; frames, rendering, UPDATE and LATE_UPDATE systems and the game's UI
 * go on, and a frame's actions (engGetActionState) still answer, for a pause
 * menu. Nothing pressed or moved while paused reaches the first step after.
 * A simulation starts unpaused. ENG_ERROR_UNSUPPORTED with no simulation
 * running in this world. */
ENG_API EngResult engSetSimulationPaused(EngWorld* world, EngBool paused);
/* ENG_FALSE with no simulation running, or a world that is not valid. */
ENG_API EngBool engIsSimulationPaused(EngWorld* world);

/* Where the player starts, when the host chose (the editor's Play from Here
 * and Play from Selection): the editor camera's eye, or a chosen entity's
 * place, facing yaw_degrees about +Y (0 looks down -Z, 90 down -X). The game
 * decides what that means: put its player there, or not. ENG_ERROR_NOT_FOUND
 * when the session starts as its scene says (always, in a shipped game).
 * Asked while the simulation runs, its modules' start included. */
typedef struct EngPlayStart {
    uint32_t struct_size;
    EngBool from_camera;   /* ENG_TRUE: position is the camera's eye; the game puts its own eye there */
    EngVec3 position;      /* world space */
    float yaw_degrees;
    EngEntity entity;      /* the chosen entity, in this world; 0 from the camera (or one gone) */
} EngPlayStart;
ENG_API EngResult engGetPlayStart(EngWorld* world, EngPlayStart* out);

enum {
    ENG_PHASE_FIXED_UPDATE = 0,
    ENG_PHASE_UPDATE = 1,
    ENG_PHASE_LATE_UPDATE = 2,
    ENG_PHASE_POST_PHYSICS = 3
};
typedef struct EngSystemContext {
    uint32_t struct_size;
    uint32_t reserved;     /* zero */
    double delta_seconds;
    uint64_t tick;         /* simulation steps taken, this one included in FIXED_UPDATE and POST_PHYSICS */
    EngWorld* world;
    void* user;
    /* With a query: the iteration the batch comes from, for engMarkChanged.
     * The engine moves and ends it: engQueryNext and engQueryEnd refuse it.
     * Without one: NULL. */
    EngQueryIter* iter;
} EngSystemContext;
/* With a query: called once per batch (never for an empty one). Without one:
 * called once, batch NULL. A system that lets a C++ exception out is stopped,
 * with an error in the log, and the rest run on. */
typedef void (*EngSystemFn)(const EngSystemContext* context, const EngQueryBatch* batch);

typedef struct EngSystemDesc {
    uint32_t struct_size;
    EngPhase phase;
    const char* name;      /* namespaced and unique: "apollo.descent_engine" */
    EngQuery query;        /* 0: none. Not destroyable while a system uses it */
    EngBool parallel;      /* not in this version: ENG_TRUE is refused by name */
    EngSystemFn fn;
    void* user;
    /* Names of systems in the same phase that must run first. A name
     * nobody has created is not an error: once a system has that name, the
     * order holds from the next time the phase runs. A name still unknown
     * at this system's first run is logged once, as a warning naming both,
     * so a mistyped one is seen. A cycle, or a name in another phase, is
     * refused by name, whichever system comes second. */
    const char* const* run_after;
    uint32_t run_after_count;
    uint32_t reserved;     /* must be zero */
} EngSystemDesc;
ENG_API EngResult engCreateSystem(EngWorld* world, const EngSystemDesc* desc, EngSystem* out);
/* Also from inside a system: it does not run again. */
ENG_API EngResult engDestroySystem(EngWorld* world, EngSystem system);

/* ── The change stream: what changed since you last looked ──
 * Costs nothing for a component nobody subscribes to (DR-0011). A new stream
 * first reports every entity that already has the component, as ADDED.
 * core.Transform is relative to the parent, so its stream also reports an
 * entity whose parent changed (set, cleared or another) as CHANGED.
 * Not between engQueryBegin and engQueryEnd. */
typedef uint32_t EngChangeKind;
enum { ENG_CHANGE_ADDED = 0, ENG_CHANGE_CHANGED = 1, ENG_CHANGE_REMOVED = 2 };
/* Returned as an array, so it can never grow. */
typedef struct EngChange {
    EngEntity entity;
    EngChangeKind kind;
    uint32_t reserved;  /* zero */
} EngChange;
ENG_API EngResult engSubscribeChanges(EngWorld* world, EngComponent component, EngChangeStream* out);
ENG_API EngResult engUnsubscribeChanges(EngWorld* world, EngChangeStream stream);
/* count: in, capacity; out, entries written. Call until it returns fewer than
 * the capacity. Each entity appears at most once per stream between two
 * reads: changed many times is one CHANGED; added then changed is ADDED;
 * changed then removed is REMOVED; added then removed is nothing. An entity
 * id is not reused while a stream could still report it. */
ENG_API EngResult engReadChanges(EngWorld* world, EngChangeStream stream,
                                 EngChange* out, uint32_t* count);

/* ── Time ── the frame a running simulation is on: its length, the seconds
 * since the simulation started, and how many frames it has run.
 * ENG_ERROR_UNSUPPORTED with none running. */
typedef struct EngTime {
    uint32_t struct_size;
    float delta_seconds;
    double elapsed_seconds;
    uint64_t frame;
} EngTime;
ENG_API EngResult engGetTime(EngWorld* world, EngTime* out);

/* ── Random numbers ── the simulation's own: from the seed it was started
 * with, which a take records, so a replay draws the same ones. rand, the
 * clock and std::random_device would make it another game. Each name is a
 * stream of its own, made at its first draw: what one part of a game draws
 * does not change what another gets, so name one per system ("loot",
 * "spawns"). A stream is the world's: whoever gives the name draws from the
 * same one. NULL is a stream too, the one with no name. They end with the
 * simulation. ENG_ERROR_UNSUPPORTED with none running. Not for secrets. */
/* 0 or more and less than 1. */
ENG_API EngResult engRandomFloat(EngWorld* world, const char* stream_or_null, float* out);
/* low to high, both included, each as likely; low is not above high. */
ENG_API EngResult engRandomInteger(EngWorld* world, const char* stream_or_null, int64_t low, int64_t high,
                                   int64_t* out);

/* ── Timers ── seconds of simulation time, which is fixed-step: a timer
 * fires on the same step on every machine, and not while the simulation is
 * paused. Asked, not called back: engTakeTimerFires says how many times it
 * fired since it was last asked (a repeating timer can fire more than once
 * between two asks; a one-shot fires once). A timer costs nothing between
 * asks. It is world state, and its creator's: a kit's timers are its own
 * (another kit's handle is ENG_ERROR_STALE_HANDLE to it) and end when the kit
 * stops or reloads; scripts and the program share theirs. A one-shot ends
 * when engTakeTimerFires returns its fire; a timer ends with engDestroyTimer
 * or with the simulation that made it. After its end, its handle is
 * ENG_ERROR_STALE_HANDLE, never another timer's. ENG_ERROR_UNSUPPORTED with
 * no simulation running.
 * `seconds` is finite, 0 or more, and 0.001 or more for a repeating timer. */
typedef uint32_t EngTimer;
ENG_API EngResult engCreateTimer(EngWorld* world, double seconds, EngBool repeat, EngTimer* out);
ENG_API EngResult engDestroyTimer(EngWorld* world, EngTimer timer);
ENG_API EngResult engTakeTimerFires(EngWorld* world, EngTimer timer, uint32_t* out_fires);
/* Seconds until it next fires; 0 for a one-shot that has fired (and not
 * yet been taken). */
ENG_API EngResult engGetTimerRemaining(EngWorld* world, EngTimer timer, double* out_seconds);

ENG_EXTERN_C_END
#endif /* ENG_WORLD_H */
