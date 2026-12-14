---
status: reference
---
# Start here

This page takes you from a fresh checkout to a running game with your own kit.
The C code below is compiled by the tests, so it works as written.

## 1. Words

| Word | Meaning |
|---|---|
| **engine** | the library your game runs on |
| **world** | everything in one running game: entities and their components |
| **entity** | one thing in the world: a door, a player |
| **component** | plain data on an entity: health, position |
| **system** | a function the engine calls every step |
| **kit** | your game code, built as a shared library and loaded by the engine |
| **provider** | a part you can swap: physics, rendering, audio, scripting |
| **cook** | turning source files (glTF, PNG) into the engine's own fast formats |

Two kinds of people use the engine. **Library users** write a program that links
it. **Editor users** open a project and write kits or Lua. Both use the same C
API, in [`include/eng/`](../include/eng/). C++ has a thin wrapper, `eng.hpp`.

## 2. Build it

You need CMake, Ninja and a C++20 compiler. Rust is needed too, unless you pass
`-DENGINE_WITH_RUST=OFF`.

```bash
cmake -S . -B build -G Ninja && cmake --build build
```

```bash
ctest --test-dir build -L unit
```

## 3. Make a project

```bash
build/engine_project create ~/MyGame --name MyGame
```

```bash
build/editor ~/MyGame
```

Give the editor the project's path. Without one it shows a list of projects to
open or make. A project is a folder:

| In it | What it is |
|---|---|
| `project.json` | the name, the kits to load, the providers to use |
| `assets/` | your scenes, models, sounds and scripts |
| `.cache/` | cooked files. Safe to delete; they are made again |

In the editor, **Play** starts the simulation and **Stop** puts the scene back as
it was. The `.scene` file format is in [scene-format.md](reference/scene-format.md).

## 4. Your first program

This makes an engine with no window, runs one second, and stops.

```c program
#include <eng/engine.h>
#include <stdio.h>

int main(void) {
    EngEngineDesc desc = ENG_INIT(EngEngineDesc);
    EngEngine* engine = NULL;
    int i, status = 0;
    desc.api_version = ENG_API_VERSION;
    desc.app_name = "first";
    if (engCreateEngine(&desc, &engine) != ENG_OK) {
        printf("no engine: %s\n", engGetLastErrorMessage());
        return 1;
    }
    for (i = 0; i < 60; ++i) {
        EngStepInfo info = ENG_INIT(EngStepInfo);
        if (engStepWithDelta(engine, 1.0 / 60.0, &info) != ENG_OK) {
            printf("step failed: %s\n", engGetLastErrorMessage());
            status = 1;
            break;
        }
    }
    engDestroyEngine(engine);
    return status;
}
```

It shows the four habits the whole API uses:

1. Fill a description with `ENG_INIT`, so new fields get safe values.
2. Check the `EngResult`. `engGetLastErrorMessage()` says what went wrong.
3. `ENG_NOT_READY` is not an error. It means ask again later.
4. Destroy what you create.

For a window, call `engCreateWindow`, then each frame call `engPumpEvents` and
`engStep`. Your program owns the loop.

## 5. Your first kit

A kit is one file that exports `engModuleEntry`. This one makes entities lose
health over time.

```c kit
#define ENG_CLIENT_IMPLEMENTATION
#include <eng/eng_client.h>
#include <stddef.h>

typedef struct Health { float current, max; } Health;

/* Called every simulation step, once for each group of entities. */
static void drain(const EngSystemContext* ctx, const EngQueryBatch* batch) {
    Health* h = (Health*)batch->columns[0];
    uint32_t i;
    for (i = 0; i < batch->count; ++i)
        h[i].current -= (float)ctx->delta_seconds;
}

/* Called when Play starts: say what the kit's data is and what runs. */
static EngResult onWorldStart(EngWorld* world, void* state, void** world_state) {
    static const EngFieldDesc fields[] = {
        { "current", ENG_FIELD_F32, offsetof(Health, current), 1, 0 },
        { "max", ENG_FIELD_F32, offsetof(Health, max), 1, 0 },
    };
    static const Health full = { 100.0f, 100.0f };
    EngComponentDesc cd = ENG_INIT(EngComponentDesc);
    EngQueryDesc qd = ENG_INIT(EngQueryDesc);
    EngSystemDesc sd = ENG_INIT(EngSystemDesc);
    EngQueryTerm term = { 0 };
    EngComponent health;
    EngResult r;
    (void)state;
    (void)world_state;

    cd.name = "mygame.Health";
    cd.flags = ENG_COMPONENT_EDITOR_ADDABLE;   /* shown in the editor */
    cd.size = sizeof(Health);
    cd.align = 4;
    cd.fields = fields;
    cd.field_count = 2;
    cd.defaults = &full;
    if ((r = engRegisterComponent(world, &cd, &health)) != ENG_OK) return r;

    term.component = health;
    term.access = ENG_ACCESS_WRITE;
    term.size = sizeof(Health);
    qd.terms = &term;
    qd.term_count = 1;
    if ((r = engCreateQuery(world, &qd, &sd.query)) != ENG_OK) return r;

    sd.phase = ENG_PHASE_FIXED_UPDATE;
    sd.name = "mygame.drain";
    sd.fn = drain;
    {
        EngSystem system;
        return engCreateSystem(world, &sd, &system);
    }
}

ENG_MODULE_EXPORT const EngModuleDesc* engModuleEntry(EngGetProcFn get_proc);
ENG_MODULE_EXPORT const EngModuleDesc* engModuleEntry(EngGetProcFn get_proc) {
    static EngModuleDesc desc;
    if (engClientLoad(get_proc, NULL) != ENG_OK) return NULL;
    desc.struct_size = sizeof desc;
    desc.api_version = ENG_API_VERSION;
    desc.name = "mygame";
    desc.version = "0.1.0";
    desc.on_world_start = onWorldStart;
    return &desc;
}
```

Save it in the project as `kits/mygame/mygame.c`, with this
`kits/mygame/CMakeLists.txt` beside it. The kit links nothing of the engine; it
needs only `include/`.

```cmake kit
cmake_minimum_required(VERSION 3.20)
project(mygame C)
set(ENGINE_ROOT "" CACHE PATH "the engine checkout")
add_library(mygame MODULE mygame.c)
target_include_directories(mygame PRIVATE ${ENGINE_ROOT}/include)
target_compile_definitions(mygame PRIVATE ENG_CLIENT)
set_target_properties(mygame PROPERTIES PREFIX "" C_STANDARD 99
                      LIBRARY_OUTPUT_DIRECTORY $<1:${CMAKE_BINARY_DIR}>)
```

(`$<1:...>` keeps Visual Studio from putting the file in a `Debug` folder.)
Build it from the engine checkout; on Windows, the same in PowerShell, with
your project's full path for `~/MyGame`:

```bash kit
cmake -S ~/MyGame/kits/mygame -B ~/MyGame/kits/mygame/build "-DENGINE_ROOT=$PWD"
```

```bash kit
cmake --build ~/MyGame/kits/mygame/build
```

Then name the built file in `project.json`, from the project folder and with its
extension (`.so` on macOS and Linux, `.dll` on Windows):

```json kit
"kits": [ { "name": "mygame", "module": "kits/mygame/build/mygame.so", "enabled": true } ]
```

Keep the kit in this layout: `engine_build` builds it again from the folder two
above the file `project.json` names, so that folder holds the `CMakeLists.txt`.

Rules worth knowing on day one:

- Keep what the game depends on in **components**. They are saved, hashed and
  replayed. Your own `state` and `world_state` are not.
- Never keep one world's handles for the next. Use `world_state` (C) or
  `eng::PerWorld` (C++).
- Change simulation data in `ENG_PHASE_FIXED_UPDATE`. Do visual work in
  `ENG_PHASE_LATE_UPDATE`.
- Until 1.0 you rebuild a kit when its API changes. From 1.0 a kit keeps working
  ([DR-0041](process/decisions/README.md)).

## 6. Ship it

```bash
build/engine_build ~/MyGame --dist ~/MyGame-dist
```

The result holds the player, your kits and the cooked files your scenes use. It
has no editor and no cooker.

## 7. Where next

| You want to | Read |
|---|---|
| look up a C function | the headers: [`include/eng/`](../include/eng/), or make one page of them with `python3 scripts/gen_api_reference.py` |
| write Lua | [scripting.md](guides/scripting.md), [scripting-api.md](guides/scripting-api.md) |
| write a scene by hand | [scene-format.md](reference/scene-format.md) |
| swap physics, audio or the renderer | [provider-manifest.md](reference/provider-manifest.md), [contracts](contracts/README.md) |
| understand the engine's parts | [ARCHITECTURE.md](../ARCHITECTURE.md) |
| work on the engine itself | [docs/README.md](README.md) |
