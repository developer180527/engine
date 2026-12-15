// minimal_game — the smallest game on the engine's API, the C API (<eng/engine.h>).
//
// An engine, a window and a world; a camera, a sun and a ring of cubes; the
// engine's loop until the window closes. Nothing here includes an engine
// header beyond include/eng/, so it builds as any game outside the repo does.
#include <eng/engine.h>

#include <cmath>
#include <cstdio>

// A transform at (x, y, z), turned `angle` radians about the X axis.
static EngTransform at(float x, float y, float z, float pitch = 0.0f) {
    EngTransform t{};
    t.position = {x, y, z};
    t.rotation = {std::sin(pitch * 0.5f), 0.0f, 0.0f, std::cos(pitch * 0.5f)};
    t.scale = {1.0f, 1.0f, 1.0f};
    return t;
}

static EngEntity spawn(EngWorld* w, const char* name, const EngTransform& t) {
    EngEntity e = 0;
    engCreateEntity(w, name, &e);
    engAddComponent(w, e, engFindComponent(w, "core.Transform"), &t, sizeof t);
    return e;
}

int main() {
    EngEngineDesc d = ENG_INIT(EngEngineDesc);
    d.api_version = ENG_API_VERSION;
    d.app_name = "minimal_game";
    EngEngine* engine = nullptr;
    if (engCreateEngine(&d, &engine) != ENG_OK) { std::printf("%s\n", engGetLastErrorMessage()); return 1; }

    EngWindowDesc wd = ENG_INIT(EngWindowDesc);
    wd.title = "minimal_game";
    EngWindow window = 0;
    EngWorld* world = nullptr;
    if (engCreateWindow(engine, &wd, &window) != ENG_OK || engCreateWorld(engine, nullptr, &world) != ENG_OK) {
        std::printf("%s\n", engGetLastErrorMessage());
        engDestroyEngine(engine);
        return 1;
    }

    // The camera: above and behind the ring, pitched down. Its defaults make
    // it the primary camera, the one the window shows.
    const EngEntity cam = spawn(world, "MainCamera", at(0.0f, 6.0f, 16.0f, -0.25f));
    engAddComponent(world, cam, engFindComponent(world, "core.Camera"), nullptr, 0);

    // The sun, pitched down about 50 degrees (a light shines along its -Z).
    const EngEntity sun = spawn(world, "Sun", at(0.0f, 0.0f, 0.0f, -0.9f));
    engAddComponent(world, sun, engFindComponent(world, "core.Light"), nullptr, 0);   // directional, white

    // Eight cubes in a ring.
    EngMeshRenderer mr{};
    if (engGetPrimitiveMesh(world, ENG_PRIMITIVE_CUBE, &mr.mesh) == ENG_OK) {
        const EngComponent renderer = engFindComponent(world, "core.MeshRenderer");
        for (int i = 0; i < 8; ++i) {
            const float a = 6.2831853f * i / 8.0f;
            const EngEntity e = spawn(world, nullptr, at(5.0f * std::cos(a), 0.0f, 5.0f * std::sin(a)));
            engAddComponent(world, e, renderer, &mr, sizeof mr);
        }
    }

    // The engine's loop: steps the world and draws it, until the window closes.
    const EngResult r = engRun(engine, nullptr, nullptr);
    engDestroyWorld(world);
    engDestroyEngine(engine);
    return r == ENG_OK ? 0 : 1;
}
