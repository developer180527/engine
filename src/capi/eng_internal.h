#pragma once
// ── eng_internal — first-party and test access under the C API (WO-070) ──────
// NOT part of the C API and never installed. Tests use it to set the world up
// through engine internals, because the C world API (WO-073) does not exist
// yet. Delete each use once eng_world.h can do the same.
#include <exception>
#include <functional>
#include <memory>
#include <eng/engine.h>

class EngineRuntime;
namespace flecs { struct world; }

// The runtime under `engine`, starting it headless if it has not started.
// NULL (with engGetLastErrorMessage set) if it cannot start.
EngineRuntime* engInternalRuntime(EngEngine* engine);

// ── Between eng_capi.cpp and eng_world.cpp (WO-073) ──────────────────────────
#include <string>
// The engine's one world handle, or null; eng_world.cpp sets it.
EngWorld*& engInternalWorldSlot(EngEngine* engine);
// Called by engDestroyEngine before the runtime shuts down.
void engInternalDestroyWorld(EngWorld* world);
// Sets this thread's engGetLastErrorMessage.
void engInternalSetError(std::string message);
// ENG_OK if `text` is NULL or UTF-8; else ENG_ERROR_INVALID_ARGUMENT, with
// the error naming `what` and where the first bad byte is (WO-110).
EngResult engInternalCheckText(const char* text, const char* what);
// The flecs id behind a component handle, for tests and benches; 0 if none.
uint64_t engInternalComponentId(EngWorld* world, EngComponent component);
// For the calls beyond the world (eng_input.h, eng_physics.h, eng_debug.h;
// eng_play.cpp): the runtime and flecs world under a world handle, and its
// entity check (setting the error as every eng* call does).
EngineRuntime* engInternalWorldRuntime(EngWorld* world);
flecs::world* engInternalWorldFlecs(EngWorld* world);
EngResult engInternalCheckEntity(EngWorld* world, EngEntity entity);
// And not one the engine keeps: for a call that changes it (BUG-0134).
EngResult engInternalCheckOwnEntity(EngWorld* world, EngEntity entity);
// Live, and on its own thread (eng_live.h), setting the error. Before anything
// of it is read.
EngResult engInternalCheckWorld(EngWorld* world);
EngResult engInternalCheckEngine(const EngEngine* engine);
// The query iterations open now, and: end every one opened since there were
// `keep`. True if there was one. Around each call into a kit.
size_t engInternalOpenIterations(EngWorld* world);
bool engInternalCloseIterations(EngWorld* world, size_t keep);
// Runs a kit's code; what it threw, or "" for nothing. An exception of the
// kit's must not unwind through the engine's frame (BUG-0135).
template <class F>
std::string engInternalThrown(F&& f) {
    try {
        f();
        return {};
    } catch (const std::exception& e) {
        return std::string("an exception (") + e.what() + ")";
    } catch (...) {
        return "an exception";
    }
}

// ── Functions a host adds to engGetProc ──────────────────────────────────────
// The editor's (eng_editor.h, WO-137): engGetProc asks this after its own
// table, so a player, which sets none, has no engEditor* function. Main
// thread, before any module loads.
EngProc (*&engInternalExtraProcs())(const char* name);

// ── Modules (eng_module.h, WO-073 part 3) ────────────────────────────────────
// Reads and checks a module's description; at names it in the message.
EngResult engInternalReadModule(const EngModuleDesc* in, const std::string& at, EngModuleDesc& out, std::string& why);
// True while a module's callback runs: no world is created or destroyed then.
bool engInternalInModuleCall(EngEngine* engine);
// A module's declared components (EngModuleDesc.components) registered in fw:
// before its on_world_start, and in the edited world when a project kit loads.
// One refused: its error, naming the module and the component.
EngResult engInternalRegisterDeclared(flecs::world& fw, const EngModuleDesc& m);
// on_world_start for every module, in order. One failing stops the ones
// started, in reverse, and the error names it.
EngResult engInternalStartModules(EngEngine* engine, EngWorld* world);
// on_world_stop for every module started, in reverse.
void engInternalStopModules(EngEngine* engine, EngWorld* world);

// ── The world a project's C kits share (WO-094) ──────────────────────────────
// The C world of a simulation world: made at the first hold, and gone when the
// program (engCreateWorld) and every C kit have let go.
EngWorld* engInternalAcquireKitWorld(EngineRuntime* rt, flecs::world& world);
// The renderer a game's window is drawn by behind EngRendererProvider
// (WO-099): forward-bgfx when this build has it, else null (IRenderer). The
// C API's window boot and engine_host both ask here.
const struct EngRendererProvider* engInternalGameRenderer();
void engInternalReleaseKitWorld(EngWorld* world);
// For tests: as if an engine component had been this size in an earlier version.
void engInternalAddOlderSize(EngWorld* world, EngComponent component, uint32_t size);
// A loaded kit that saw the world: the EngWorld outlives its simulation (it
// ENDS, and every call on it is refused) until every retain is forgotten, so a
// kit's handle ended at its unload never reads freed memory.
void engInternalRetainKitWorld(EngWorld* world);
void engInternalForgetKitWorld(EngWorld* world);
// A system or a query iteration is running in it.
bool engInternalWorldBusy(EngWorld* world);
// What is created from now on is owner's; returns the owner before.
const void* engInternalSetOwner(EngWorld* world, const void* owner);
// Whose a thing created now is (null: a script's, the program's).
const void* engInternalOwner(EngWorld* world);
// What owner is called where what it made is named (a system that threw):
// "kit 'combat'". Forgotten with its things (engInternalDropOwned).
void engInternalNameOwner(EngWorld* world, const void* owner, const std::string& name);
// Destroys owner's systems, queries and timers (a C kit stopping, or
// reloading); returns how many.
uint32_t engInternalDropOwned(EngWorld* world, const void* owner);
// C modules from a project's manifest: installs the loader on rt's kit host.
// Its kits are given `engine`, which outlives rt. Null (the editor, a test): a
// stand-in that owns no frame and no window, whose engRequestQuit calls onQuit
// (from inside a frame: only note it) and is forgotten at the next Play.
void engInternalHostCModules(EngineRuntime* rt, EngEngine* engine = nullptr, std::function<void()> onQuit = {});
std::shared_ptr<EngEngine> engInternalMakeHostEngine(EngineRuntime* rt, std::function<void()> onQuit);
void engInternalHostPlays(EngEngine* engine);   // a Play starts
void engInternalSetWorldHost(EngWorld* world, EngEngine* engine);
// REFUSED, naming call, when a frame (or a start, or the end) of it is running,
// or when a host owns its frame. For what only a program does, between frames.
EngResult engInternalFrameIsYours(const EngEngine* engine, const char* call);

// ── The C API in game scripts: `eng` (src/capi/eng_lua.cpp, DR-0028) ─────────
// Before plugins attach, so the scripting provider installs it in its Lua
// state; engInternalHostCModules then gives it the engine scripts' window
// calls go to (the program's, or the editor's stand-in).
void engInternalHostLua(EngineRuntime* rt);
void engInternalLuaEngine(EngineRuntime* rt, EngEngine* engine);

// ── C components in the editor (WO-096 part 2) ───────────────────────────────
// A C kit runs in the simulation world only; the editor edits another. After a
// kit starts, its components are registered in the edited world too, as a C++
// kit's onAttach registers its own there, so a designer can add and edit them.
#include <vector>
namespace EntitySerde { struct DynamicField; }
// Registers in `to` every C component `from` has and `to` has not (engine
// ones aside), and hands `to`'s kept scene data to each. Returns how many.
uint32_t engInternalMirrorComponents(flecs::world& from, flecs::world& to);
// The C components registered in w, engine ones aside. Valid while w lives.
struct EngInternalKitComponent {
    const char* name;
    uint64_t id;
    uint32_t size, flags;   // flags: EngComponentDesc.flags
    const std::vector<EntitySerde::DynamicField>* fields;
};
std::vector<EngInternalKitComponent> engInternalKitComponents(flecs::world& w);
// Adds C component `component` to `entity` with its registered defaults.
// False if it is not one, or the entity has it already.
bool engInternalAddKitComponent(flecs::world& w, uint64_t entity, uint64_t component);
