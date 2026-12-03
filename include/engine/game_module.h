#pragma once
// ── Game module contract — C++ hot reload ───────────────────────────────────
// A game compiles to a shared library; engine_host loads it, adapts it into
// the plugin registry, and reloads the library whenever it changes on disk.
// All world state (entities, components, assets) lives in the HOST — it
// survives reloads. Module-internal state does not: keep state in
// components, keep logic in the module.
//
//   class MyGame final : public IEnginePlugin { ... };   // module-internal
//   ENGINE_GAME_MODULE(MyGame)
//
// THE BOUNDARY IS C. No C++ type crosses it: the module exports a plain
// function-pointer table (EngineGameModuleV1) — your IEnginePlugin class and
// its vtable stay entirely inside the module; the host wraps the table in a
// host-side adapter. This removes the vtable/RTTI/exception-ABI class of
// hot-reload bugs by construction, and structurally prevents STL containers,
// lambdas or polymorphic types from leaking into the contract.
//
// Reload cycle (sim keeps running, world persists):
//   old: onSimulationStop -> onDetach -> destroy -> dlclose
//   new: dlopen -> create -> onAttach -> onSimulationStart(same world)
//
// Engine services from inside a module: the C API (engine/engine_api.h) —
// those calls execute host-side. Header-inline singletons (Input::,
// InputSystem::get()) duplicate across the dylib boundary; never use them.
#include "runtime/plugin.h"           // module-internal convenience interface
#include "runtime/runtime_context.h"
#include <flecs.h>
#include <stdint.h>
#include "engine_export.h"

// Shared component headers — these define the layout hash below.
#include "core/transform.h"
#include "components/name.h"
#include "components/mesh_renderer.h"
#include "components/skinned_mesh.h"
#include "components/animator.h"
#include "components/camera.h"
#include "components/light.h"
#include "components/rigid_body.h"
#include "components/character_controller.h"
#include "components/character_state.h"
#include "components/script_component.h"
#include "components/collision_events.h"
#include "components/entity_id.h"

// ── Compatibility checks (all enforced by the host at load) ─────────────────
//  1. structSize       — exact table size for this version
//  2. apiVersion       — bumped when the table/contract changes shape
//  3. abiFingerprint   — compiler + C++ std + build mode + flecs version, baked at compile
//                        time; catches debug-vs-release and cross-compiler
//  4. componentLayoutHash — sizeof/alignof of every shared component struct
//                        (and RuntimeContext), plus each one's kAbiRevision
//                        (its meaning, WO-051). World data SURVIVES reloads,
//                        so a module compiled against changed component
//                        layouts would misread live ECS memory; the hash
//                        turns that silent corruption into a refusal with
//                        a "restart the host" message.
#define ENGINE_GAME_API_VERSION 4   /* v4: + frame hook (render-rate) */

#ifdef NDEBUG
    #define ENGINE_ABI_BUILD_MODE "release"
#else
    #define ENGINE_ABI_BUILD_MODE "debug"
#endif
#define ENGINE_ABI_STR2(x) #x
#define ENGINE_ABI_STR(x)  ENGINE_ABI_STR2(x)

// ── Compiler identity, which is not spelled the same everywhere ─────────────
// This used __VERSION__ directly. That is a GCC/Clang macro; MSVC does not
// define it, so on Windows the fingerprint did not merely lose precision — it
// FAILED TO COMPILE ("'__VERSION__': undeclared identifier", C2143/C2059
// cascading through module_loader.h and kit_host.h). The whole kit-loading ABI
// gate was unbuildable on the one platform whose ABI rules differ most.
//
// _MSC_FULL_VER is the right granularity for MSVC, not _MSC_VER: the STL's
// layout can change between toolset patch releases, and this check exists
// precisely to refuse a module built by a different compiler than the host.
#if defined(_MSC_VER) && !defined(__clang__)
    #define ENGINE_ABI_COMPILER "msvc" ENGINE_ABI_STR(_MSC_FULL_VER)
#elif defined(__VERSION__)
    #define ENGINE_ABI_COMPILER __VERSION__
#else
    // Refusing to guess beats a fingerprint that silently matches across two
    // different compilers — which is the exact failure it exists to catch.
    #define ENGINE_ABI_COMPILER "unknown-compiler"
#endif

// The flecs version too: a C++ kit compiles flecs' C++ API into itself (its
// templates and their structs are inline), so a kit built against one flecs
// and loaded into a host built with another misreads the host's flecs
// structures. Without this, the flecs 4.1.6 update (WO-101 stage 3) let a
// CombatKit built the same morning load, and crash in flecs' each_delegate
// inside the kit, instead of being refused by name.
#define ENGINE_ABI_FINGERPRINT \
    ENGINE_ABI_COMPILER "|c++" ENGINE_ABI_STR(__cplusplus) \
    "|api" ENGINE_ABI_STR(ENGINE_GAME_API_VERSION) "|" ENGINE_ABI_BUILD_MODE \
    "|flecs" ENGINE_ABI_STR(FLECS_VERSION_MAJOR) "." ENGINE_ABI_STR(FLECS_VERSION_MINOR) \
    "." ENGINE_ABI_STR(FLECS_VERSION_PATCH)

namespace engine_abi {
constexpr uint64_t kFnvBasis = 1469598103934665603ull;
constexpr uint64_t kFnvPrime = 1099511628211ull;
constexpr uint64_t mix(uint64_t h, uint64_t v) { return (h ^ v) * kFnvPrime; }

// Every component (and RuntimeContext) in the kit ABI, once. The hash and the
// revision table below both expand it, so they cannot cover different sets.
#define ENGINE_ABI_COMPONENTS(X) \
    X(Transform) X(Name) X(MeshRenderer) X(SkinnedMesh) X(Animator) X(Camera) \
    X(Light) X(RigidBody) X(CharacterController) X(CharacterState) \
    X(ScriptComponent)                                                       \
    X(CollisionEvents) X(EntityId) X(RuntimeContext)

// sizeof and alignof catch a change of LAYOUT. A change of MEANING with the
// same bytes (WO-048 kept CollisionEvents on bodies with empty lists, where it
// used to be removed) is each type's kAbiRevision (WO-051), folded in when it
// is not 0 so a hash from before revisions existed is unchanged until a bump.
// `withRevisions = false` is that older hash: what a kit built before WO-051
// reports, which the gate tests use to stand in for one.
constexpr uint64_t componentLayoutHash(bool withRevisions = true) {
    uint64_t h = kFnvBasis;
#define ENGINE_ABI_HASH_TYPE(T) h = mix(mix(h, sizeof(T)), alignof(T)); \
    if (withRevisions && T::kAbiRevision != 0) h = mix(h, T::kAbiRevision);
    ENGINE_ABI_COMPONENTS(ENGINE_ABI_HASH_TYPE)
#undef ENGINE_ABI_HASH_TYPE
    return h;
}
} // namespace engine_abi

// ── Which MEANING of each component a module was built against (WO-051) ──────
// The layout hash says THAT something changed; this says WHAT, so the host can
// refuse a kit by naming the component and its migration note. A module built
// before this export existed has none: the host reads it as revision 0 for
// every component.
extern "C" {
typedef struct EngineComponentRevision {
    const char* name;       // the C++ type name, e.g. "CollisionEvents"
    uint32_t    revision;   // its kAbiRevision when the module was compiled
} EngineComponentRevision;
typedef const EngineComponentRevision* (*EngineModuleComponentRevisionsV1Fn)(int* count);
}

namespace engine_abi {
inline constexpr EngineComponentRevision kComponentRevisions[] = {
#define ENGINE_ABI_REVISION_ROW(T) { #T, T::kAbiRevision },
    ENGINE_ABI_COMPONENTS(ENGINE_ABI_REVISION_ROW)
#undef ENGINE_ABI_REVISION_ROW
};
inline constexpr int kComponentCount =
    (int)(sizeof(kComponentRevisions) / sizeof(kComponentRevisions[0]));
} // namespace engine_abi

// Why the host loaded the module — delivered via the (nullable) loadReason
// table entry, so a module can distinguish a cold start from a live swap.
typedef enum EngineModuleLoadReason {
    ENGINE_MODULE_LOAD_INITIAL   = 0,
    ENGINE_MODULE_LOAD_HOTRELOAD = 1,
} EngineModuleLoadReason;

// ── The boundary table — C types ONLY ────────────────────────────────────────
// Function pointers may be null (host checks every call). `user` is the
// module's instance; creation/destruction both happen module-side so
// allocators match — the host never deletes anything from this table.
// Evolution: V2 appends a new struct + new create symbol; V1 keeps working.
extern "C" {
typedef struct EngineGameModuleV1 {
    uint32_t    structSize;          // = sizeof(EngineGameModuleV1)
    uint32_t    apiVersion;          // = ENGINE_GAME_API_VERSION
    const char* abiFingerprint;      // = ENGINE_ABI_FINGERPRINT
    uint64_t    componentLayoutHash; // = engine_abi::componentLayoutHash()
    const char* name;
    const char* version;
    void*       user;

    void (*attach)     (void* user, void* runtimeContext /*RuntimeContext*/);
    void (*detach)     (void* user);
    void (*simStart)   (void* user, ecs_world_t* world);
    void (*simStop)    (void* user);
    void (*update)     (void* user, ecs_world_t* world, float dt);
    void (*physicsStep)(void* user, ecs_world_t* world, float dt);
    void (*postPhysics)(void* user, ecs_world_t* world);
    void (*loadReason) (void* user, int reason);   // nullable, optional
    void (*editorUi)   (void* user);               // nullable; draws via engineUi* facade
    void (*frame)      (void* user, ecs_world_t* world, float dt); // nullable;
                       // RENDER-RATE (between/after fixed sim steps): camera
                       // late-latch, presentation-only state. Never mutate
                       // gameplay here.
} EngineGameModuleV1;

typedef EngineGameModuleV1* (*EngineGameModuleCreateV1Fn)(void);
typedef void                (*EngineGameModuleDestroyV1Fn)(EngineGameModuleV1*);
}

// ── ENGINE_GAME_MODULE — place once in the module's main TU ─────────────────
// Generates the C table from an IEnginePlugin-derived class. The class and
// its vtable never cross the boundary; only these thunks do.
// Naming convention: engineGameModule* exports are reserved for game modules;
// future module kinds get their own prefix (engineEditorModule*, ...).
#define ENGINE_GAME_MODULE(PluginType)                                         \
    static void _egm_attach(void* u, void* c) {                                \
        static_cast<PluginType*>(u)->onAttach(                                 \
            *static_cast<RuntimeContext*>(c));                                 \
    }                                                                          \
    static void _egm_detach(void* u) {                                         \
        static_cast<PluginType*>(u)->onDetach();                               \
    }                                                                          \
    static void _egm_simStart(void* u, ecs_world_t* w) {                       \
        flecs::world wv(w);                                                    \
        static_cast<PluginType*>(u)->onSimulationStart(wv);                    \
    }                                                                          \
    static void _egm_simStop(void* u) {                                        \
        static_cast<PluginType*>(u)->onSimulationStop();                       \
    }                                                                          \
    static void _egm_update(void* u, ecs_world_t* w, float dt) {               \
        flecs::world wv(w);                                                    \
        static_cast<PluginType*>(u)->onUpdate(wv, dt);                         \
    }                                                                          \
    static void _egm_physics(void* u, ecs_world_t* w, float dt) {              \
        flecs::world wv(w);                                                    \
        static_cast<PluginType*>(u)->onPhysicsStep(wv, dt);                    \
    }                                                                          \
    static void _egm_post(void* u, ecs_world_t* w) {                           \
        flecs::world wv(w);                                                    \
        static_cast<PluginType*>(u)->onPostPhysics(wv);                        \
    }                                                                          \
    static void _egm_editorUi(void* u) {                                       \
        static_cast<PluginType*>(u)->onEditorUI();                             \
    }                                                                          \
    static void _egm_frame(void* u, ecs_world_t* w, float dt) {                \
        flecs::world wv(w);                                                    \
        static_cast<PluginType*>(u)->onFrame(wv, dt);                          \
    }                                                                          \
    extern "C" ENGINE_MODULE_EXPORT                          \
    EngineGameModuleV1* engineGameModuleCreateV1(void) {                       \
        auto* p = new PluginType();                                            \
        auto* t = new EngineGameModuleV1{};                                    \
        t->structSize          = sizeof(EngineGameModuleV1);                   \
        t->apiVersion          = ENGINE_GAME_API_VERSION;                      \
        t->abiFingerprint      = ENGINE_ABI_FINGERPRINT;                       \
        t->componentLayoutHash = engine_abi::componentLayoutHash();            \
        t->name        = p->name();                                            \
        t->version     = p->version();                                         \
        t->user        = p;                                                    \
        t->attach      = _egm_attach;                                          \
        t->detach      = _egm_detach;                                          \
        t->simStart    = _egm_simStart;                                        \
        t->simStop     = _egm_simStop;                                         \
        t->update      = _egm_update;                                          \
        t->physicsStep = _egm_physics;                                         \
        t->postPhysics = _egm_post;                                            \
        t->editorUi    = _egm_editorUi;                                        \
        t->frame       = _egm_frame;                                        \
        t->loadReason  = nullptr; /* fill in a custom create if you need it */ \
        return t;                                                              \
    }                                                                          \
    extern "C" ENGINE_MODULE_EXPORT                                            \
    const EngineComponentRevision* engineModuleComponentRevisionsV1(int* n) {  \
        if (n) *n = engine_abi::kComponentCount;                               \
        return engine_abi::kComponentRevisions;                                \
    }                                                                          \
    extern "C" ENGINE_MODULE_EXPORT                          \
    void engineGameModuleDestroyV1(EngineGameModuleV1* t) {                    \
        if (!t) return;                                                        \
        delete static_cast<PluginType*>(t->user);                              \
        delete t;                                                              \
    }

// ── Design notes & accepted risks ────────────────────────────────────────────
// Eliminated by construction:
//   • C++ vtable/RTTI/exception ABI across the boundary  (C table only)
//   • STL/lambda/polymorphic types in the contract        (C types only)
//   • host deleting module memory                         (destroy fn only)
//   • optional-export configuration matrix                (nullable fields
//     in ONE struct; structSize gates additive evolution)
// Detected and refused at load:
//   • debug/release & cross-compiler mixes                (fingerprint)
//   • shared component/RuntimeContext layout drift        (layout hash)
//   • a component whose meaning changed (kAbiRevision)    (hash; named by
//     engineModuleComponentRevisionsV1)
// Still inherent — discipline, not mechanism:
//   • module globals/statics/threads/callbacks outliving dlclose: release
//     everything module-pointing in onDetach/onSimulationStop
//   • layout hash sees sizeof/alignof, not field order: same-size field
//     swaps slip through (rare; restart when editing components anyway)
//   • the fingerprint is a heuristic: it cannot see every ABI-relevant
//     flag (sanitizers, packing pragmas, stdlib variants), and identical
//     toolchains can still differ semantically
//   • code swaps under live data: the new code may hold assumptions the
//     old world never satisfied — semantic skew is undetectable in general
//   • this is a DEV-TIME contract for a cooperative build environment,
//     not a stable public ABI.
// How game code reaches a SHIPPED game — two paths, and only one of them
// loads modules (this comment used to claim shipped games never dlopen):
//   • engine_build → engine_player + kits/  (the default): kits are built as
//     real shared libraries and loaded IN PLACE through modload::ModuleLibrary
//     (Reload::Never). That is dlopen/LoadLibrary, and this table is the ABI.
//   • a game that links engine::runtime itself (samples/minimal_game):
//     IEnginePlugin classes are registered directly with
//     engine.plugins().add(...). Nothing is dlopened, and this table and the
//     ENGINE_GAME_MODULE macro are not involved.
// What does NOT exist: statically linking modules written with
// ENGINE_GAME_MODULE. The macro exports fixed C names, so two such modules in
// one binary collide at link time, and nothing registers the table without
// dlsym. Platforms with no dynamic loader (consoles, iOS) need that — WO-025.
