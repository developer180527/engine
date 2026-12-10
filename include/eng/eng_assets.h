/* UNSTABLE (0.x): see eng_base.h.
 *
 * eng_assets.h: cooked meshes, textures and scenes, loaded while a simulation
 * runs, and materials let go.
 *
 * Handles are the engine's asset registries' ids, as core.MeshRenderer holds
 * them; 0 is none. `path` is the cooked file's, as the project's cache names
 * it ("models/crate.cmesh", "levels/one.scene"). What a caller loads stays
 * loaded until it unloads it, or the engine ends. Every call here is
 * ENG_ERROR_UNSUPPORTED with no simulation running in this world. */
#ifndef ENG_ASSETS_H
#define ENG_ASSETS_H
#include "eng_base.h"

ENG_EXTERN_C_BEGIN

/* ── Meshes and textures ──
 * Loaded now, on the calling thread. ENG_ERROR_NOT_FOUND when the file is not
 * there or does not load (the log says why). */
ENG_API EngResult engLoadMesh(EngWorld* world, const char* path, uint32_t* out_mesh);
ENG_API EngResult engLoadTexture(EngWorld* world, const char* path, uint32_t* out_texture);
/* ENG_ERROR_NOT_FOUND for a handle that is not loaded. */
ENG_API EngResult engUnloadMesh(EngWorld* world, uint32_t mesh);
ENG_API EngResult engUnloadTexture(EngWorld* world, uint32_t texture);
/* A material from engLoadMaterial or engCreateMaterial (eng_components.h),
 * with or without a simulation running. ENG_ERROR_REFUSED for a material the
 * engine holds (a model's, or a UI panel's from engUiCreatePanel, which
 * engUiDestroyPanel releases); ENG_ERROR_NOT_FOUND for none. */
ENG_API EngResult engUnloadMaterial(EngWorld* world, uint32_t material);

/* Loaded in the background: request it, then ask each frame. *out is the
 * handle once it has loaded, and 0 until then; engIsAssetLoading says whether
 * a 0 is still on its way (a path never requested, or one that failed, is
 * not). Requesting a path twice loads it once. */
ENG_API EngResult engRequestMesh(EngWorld* world, const char* path);
ENG_API EngResult engRequestTexture(EngWorld* world, const char* path);
ENG_API EngResult engGetLoadedMesh(EngWorld* world, const char* path, uint32_t* out_mesh);
ENG_API EngResult engGetLoadedTexture(EngWorld* world, const char* path, uint32_t* out_texture);
ENG_API EngBool engIsAssetLoading(EngWorld* world, const char* path);

/* How many of each the engine holds now, whoever loaded them. */
typedef struct EngAssetCounts {
    uint32_t struct_size;
    uint32_t meshes;
    uint32_t textures;
    uint32_t materials;
} EngAssetCounts;
ENG_API EngResult engGetAssetCounts(EngWorld* world, EngAssetCounts* out);

/* ── Scenes ──
 * A cooked scene's entities, added to the world; unloading destroys them. */
typedef uint32_t EngScene;
/* ENG_ERROR_NOT_FOUND when it is not there or does not load. */
ENG_API EngResult engLoadScene(EngWorld* world, const char* path, EngScene* out);
/* ENG_ERROR_NOT_FOUND for a scene that is not loaded. */
ENG_API EngResult engUnloadScene(EngWorld* world, EngScene scene);
/* Reads the file in the background, so a later engLoadScene of it is quick. */
ENG_API EngResult engPreloadScene(EngWorld* world, const char* path);
/* Whether a preloaded scene's file has been read. */
ENG_API EngBool engIsSceneReady(EngWorld* world, const char* path);
/* The entities a loaded scene added. ENG_ERROR_NOT_FOUND for one not loaded. */
ENG_API EngResult engGetSceneEntityCount(EngWorld* world, EngScene scene, uint32_t* out);
/* Scenes loaded now. 0 with no simulation running. */
ENG_API uint32_t engGetLoadedSceneCount(EngWorld* world);
/* The next area: every scene loaded now is unloaded, the one the simulation
 * started with included (the editor's Play, or a game's first scene), and
 * `path` is loaded in their place, with its navigation mesh (eng_nav.h) or
 * none. What the game made itself stays, its player included: that is how
 * health, ammunition and kills carry to the next area. The next scene is
 * loaded first, so one that does not load changes nothing:
 * ENG_ERROR_NOT_FOUND. Not while a query is being iterated (from a system
 * without a query, or outside a query's loop): ENG_ERROR_REFUSED. *out is
 * the new scene. While the editor's Play runs, scenes load into its world
 * and go with it at Stop. */
ENG_API EngResult engChangeScene(EngWorld* world, const char* path, EngScene* out);

/* ── Templates (prefabs) ──
 * A copy of a template: its entities, made in the world now, the first (the
 * root) in `out_root`. Each copy has its own stable ids, and a reference
 * between the template's entities points into the same copy. A .prefab is
 * cooked to "prefabs/<file name>.cooked", which is the path named here, as a
 * scene's is: a shipped game has its templates cooked, never their source.
 * The copy is the game's, like an entity it makes: destroy its root and its
 * children go too; a scene change leaves it. The template is read at the first
 * copy, and its meshes loaded once for every copy, until the simulation ends.
 * The copy is made at once even inside a script's or a system's deferred
 * scope, so its root is usable at once; what that scope queued before it (a
 * destroy, a component set) still waits for the scope's end. A copy's
 * reference to an entity whose destroy is queued is to that entity, and is
 * dead once the destroy runs, as any reference to a destroyed entity is.
 * A copy's ScriptComponent starts its script at the next update.
 * ENG_ERROR_NOT_FOUND when it is not there or is not a template;
 * ENG_ERROR_REFUSED between engQueryBegin and engQueryEnd. */
ENG_API EngResult engSpawnPrefab(EngWorld* world, const char* path, EngEntity* out_root);

ENG_EXTERN_C_END
#endif /* ENG_ASSETS_H */
