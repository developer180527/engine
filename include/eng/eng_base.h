/* UNSTABLE (0.x): built and tested, but nothing is promised before 1.0, and
 * any minor version may break (docs/plans/engine-api.md §6; DR-0028).
 * The full design is the draft in docs/plans/engine-api-draft/; this directory
 * holds only what is implemented (WO-070: the frame and the main window).
 *
 * eng_base.h: versions, results, value types, and the rules every eng header
 * follows. C99 and C++, with no other dependency. */
#ifndef ENG_BASE_H
#define ENG_BASE_H

#include <stddef.h>
#include <stdint.h>

#define ENG_API_UNSTABLE 1

/* Same major: old kits and old programs keep working, in source and in binary.
 * While major is 0, nothing is promised and any minor may break. */
#define ENG_API_VERSION_MAJOR 0
#define ENG_API_VERSION_MINOR 1
#define ENG_API_VERSION ((ENG_API_VERSION_MAJOR << 16) | ENG_API_VERSION_MINOR)

/* ENG_CLIENT: a module built with eng_client.h, whose eng* functions are its
 * own forwarding stubs (eng_module.h), so they are neither imported nor
 * exported. */
#if defined(ENG_STATIC)
#  define ENG_API
#elif defined(ENG_CLIENT)
#  if defined(__GNUC__) && !defined(_WIN32)
#    define ENG_API __attribute__((visibility("hidden")))
#  else
#    define ENG_API
#  endif
#elif defined(_WIN32)
#  if defined(ENG_BUILDING)
#    define ENG_API __declspec(dllexport)
#  else
#    define ENG_API __declspec(dllimport)
#  endif
#elif defined(__EMSCRIPTEN__) || defined(__GNUC__)
#  define ENG_API __attribute__((visibility("default")))
#else
#  define ENG_API
#endif

#ifdef __cplusplus
#  define ENG_EXTERN_C_BEGIN extern "C" {
#  define ENG_EXTERN_C_END }
#else
#  define ENG_EXTERN_C_BEGIN
#  define ENG_EXTERN_C_END
#endif

ENG_EXTERN_C_BEGIN

/* ── Rules for every call ──
 * Errors    A call that can fail returns an EngResult. One that returns a
 *           value or a yes/no instead (engFindEntity, engHasComponent) gives
 *           0 for "none" and for a bad argument alike; after a bad argument
 *           engGetLastErrorMessage says what was wrong.
 * Strings   UTF-8, NUL-terminated. The engine copies every string, array and
 *           description it is given before the call returns, so yours may be
 *           freed then. The exceptions, which the engine keeps pointing at:
 *           an EngModuleDesc (until the engine is destroyed), and the
 *           functions and `user` pointers you register. A string the engine
 *           gives you is its own: the function says how long it lasts.
 * Worlds    An EngEntity, EngComponent, EngQuery, EngSystem, EngChangeStream
 *           or EngBlob is of the world that made it. Another
 *           world's query, system, stream, component or blob is refused. An
 *           entity CANNOT be told apart: its number may be alive in both, so
 *           never carry one across (a kit: from one Play to the next). Carry
 *           its stable id (engGetEntityStableId). */

/* A 32-bit boolean: one size in every language, on every target. */
typedef uint32_t EngBool;
#define ENG_FALSE 0u
#define ENG_TRUE 1u

/* Every fallible call returns this. New values are only ever appended, so
 * treat any value you do not know as a failure. */
typedef int32_t EngResult;
enum {
    ENG_OK = 0,
    ENG_NOT_READY = 1,              /* not a failure: still loading, ask later */
    ENG_ERROR_INVALID_ARGUMENT = -1,
    ENG_ERROR_ABI_MISMATCH = -2,    /* built against an incompatible version */
    ENG_ERROR_UNSUPPORTED = -3,     /* this platform or build cannot do it */
    ENG_ERROR_NOT_FOUND = -4,
    ENG_ERROR_STALE_HANDLE = -5,    /* it existed, and has since been destroyed */
    ENG_ERROR_WRONG_THREAD = -6,    /* not the thread that made the engine or world */
    ENG_ERROR_BUFFER_TOO_SMALL = -7,/* *size now holds what is needed */
    ENG_ERROR_OUT_OF_MEMORY = -8,
    ENG_ERROR_REFUSED = -9,         /* e.g. a component layout disagrees */
    ENG_ERROR_DEVICE_LOST = -10,
    ENG_ERROR_INTERNAL = -11
};

/* Why this thread's last call failed, naming what it can. Thread-local; valid
 * until this thread's next failing call. Never NULL; never freed by the caller. */
ENG_API const char* engGetLastErrorMessage(void);

/* The running library's ENG_API_VERSION, which may be newer than the header. */
ENG_API uint32_t engGetApiVersion(void);

/* Starts a growable struct: every field but struct_size is zero, and zero is
 * always the default.   EngWindowDesc d = ENG_INIT(EngWindowDesc);
 * It is a value: assign it, pass it, return it. For a static in C, whose
 * initializer must be a constant, ENG_INIT_STATIC. */
#ifdef __cplusplus
#  define ENG_INIT(T) ([] { T v{}; v.struct_size = (uint32_t)sizeof(T); return v; }())
#  define ENG_INIT_STATIC(T) ENG_INIT(T)
#else
#  define ENG_INIT(T) ((T){ .struct_size = (uint32_t)sizeof(T) })
#  define ENG_INIT_STATIC(T) { .struct_size = (uint32_t)sizeof(T) }
#endif

/* Frozen value types: no struct_size, and they can never grow. */
typedef struct EngVec3 { float x, y, z; } EngVec3;
/* A rotation: a right-handed unit quaternion, (axis * sin(a/2), cos(a/2)) as
 * glTF, Jolt and the textbook have it. Y is up and a camera looks down -Z, so
 * +90 degrees about Y turns forward (-Z) to -X: counter-clockwise from above. */
typedef struct EngQuat { float x, y, z, w; } EngQuat;
typedef struct EngTransform {
    EngVec3 position;
    EngQuat rotation;
    EngVec3 scale;
} EngTransform;

/* Objects: opaque pointers, each owned by whoever created it. */
typedef struct EngEngine EngEngine;
typedef struct EngWorld EngWorld;

/* Handles: plain values with a generation, so a stale one is refused rather
 * than crashing, for ever: a slot at its last generation is retired, not
 * reused. Zero always means "none". An EngEntity is valid for this session and
 * its world only; save the stable id instead (engGetEntityStableId). */
typedef uint64_t EngEntity;
typedef uint32_t EngWindow;
typedef uint32_t EngMonitor;
typedef uint32_t EngView;
typedef uint32_t EngOffscreen;
typedef uint32_t EngComponent;
typedef uint32_t EngQuery;
typedef uint32_t EngSystem;
typedef uint32_t EngChangeStream;
typedef uint32_t EngAction;
typedef uint32_t EngAsset;
/* Engine-owned variable-length bytes held by a component field
 * (ENG_FIELD_BLOB, eng_world.h). 64-bit: index and generation. */
typedef uint64_t EngBlob;

ENG_EXTERN_C_END
#endif /* ENG_BASE_H */
