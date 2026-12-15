// ── SDK sample game ──────────────────────────────────────────────────────────
// A fly-around scene on the engine's API, the C API (<eng/engine.h>), from
// C++: no editor, no project, no asset files. In one program:
//
//   • an engine, a window and a world        (engCreateEngine/Window/World)
//   • input as actions, not keys             (eng_input.h: Move, Look, Sprint)
//   • the built-in meshes: cube/sphere/plane (engGetPrimitiveMesh)
//   • lights: directional, point and spot
//   • a camera entity the window is drawn from
//
// With no project the input is input.json's defaults: WASD moves (Move),
// Shift is fast (Sprint), Space rises (Jump), the mouse looks (Look), Escape
// lets the mouse go (ToggleCursor) and a click takes it back (Fire). There
// is no default action for going down: a project's input.json can add one.
#include <eng/engine.h>

#include <cmath>
#include <cstdio>

namespace {

// FPS-style fly camera: yaw about world Y, then pitch about local X, no roll.
struct FlyCamera {
    EngVec3 position{0.0f, 2.0f, 8.0f};
    float yaw = 0.0f;     // radians; + turns left
    float pitch = 0.0f;   // radians; + looks up

    EngQuat rotation() const {   // qYaw * qPitch
        const float cy = std::cos(yaw * 0.5f), sy = std::sin(yaw * 0.5f);
        const float cp = std::cos(pitch * 0.5f), sp = std::sin(pitch * 0.5f);
        return {cy * sp, sy * cp, -sy * sp, cy * cp};
    }
    // From the same yaw and pitch, so they agree with the view.
    EngVec3 forward() const {
        return {-std::cos(pitch) * std::sin(yaw), std::sin(pitch), -std::cos(pitch) * std::cos(yaw)};
    }
    EngVec3 right() const { return {std::cos(yaw), 0.0f, -std::sin(yaw)}; }
};

struct Game {
    EngWorld* world = nullptr;
    EngEntity camera = 0;
    EngComponent transform = 0;
    FlyCamera fly;
    bool skipLook = true;   // the first look after a capture is the cursor's jump
};

EngQuat aboutX(float a) { return {std::sin(a * 0.5f), 0.0f, 0.0f, std::cos(a * 0.5f)}; }

EngEntity spawn(Game& g, const char* name, EngVec3 pos, EngVec3 scale, EngQuat rot = {0, 0, 0, 1}) {
    EngEntity e = 0;
    engCreateEntity(g.world, name, &e);
    const EngTransform t{pos, rot, scale};
    engAddComponent(g.world, e, g.transform, &t, sizeof t);
    return e;
}

void mesh(Game& g, const char* name, uint32_t primitive, EngVec3 pos, EngVec3 scale) {
    EngMeshRenderer mr{};
    if (engGetPrimitiveMesh(g.world, primitive, &mr.mesh) != ENG_OK) return;
    const EngEntity e = spawn(g, name, pos, scale);
    engAddComponent(g.world, e, engFindComponent(g.world, "core.MeshRenderer"), &mr, sizeof mr);
}

// A light: the component's defaults, then what this one changes.
void light(Game& g, const char* name, EngVec3 pos, EngQuat rot, EngLightType type, EngVec3 color,
           float intensity, float range = 0.0f, float inner = 0.0f, float outer = 0.0f) {
    const EngEntity e = spawn(g, name, pos, {1, 1, 1}, rot);
    const EngComponent c = engFindComponent(g.world, "core.Light");
    engAddComponent(g.world, e, c, nullptr, 0);
    EngLight l{};
    engGetComponent(g.world, e, c, &l, sizeof l);
    l.type = type;
    l.color = color;
    l.intensity = intensity;
    if (range > 0.0f) l.range = range;
    if (inner > 0.0f) { l.spot_inner_degrees = inner; l.spot_outer_degrees = outer; }
    engSetComponent(g.world, e, c, &l, sizeof l);
}

void buildScene(Game& g) {
    // Ground and a few shapes near the origin.
    mesh(g, "Ground",      ENG_PRIMITIVE_PLANE,  {0.0f, 0.0f, 0.0f},   {12.0f, 1.0f, 12.0f});
    mesh(g, "Cube",        ENG_PRIMITIVE_CUBE,   {-2.0f, 0.5f, 0.0f},  {1.0f, 1.0f, 1.0f});
    mesh(g, "TallCube",    ENG_PRIMITIVE_CUBE,   {-2.0f, 1.75f, 0.0f}, {0.5f, 0.5f, 0.5f});
    mesh(g, "Sphere",      ENG_PRIMITIVE_SPHERE, {0.0f, 0.75f, 0.0f},  {1.5f, 1.5f, 1.5f});
    mesh(g, "SmallSphere", ENG_PRIMITIVE_SPHERE, {2.0f, 0.4f, 1.0f},   {0.8f, 0.8f, 0.8f});
    mesh(g, "Slab",        ENG_PRIMITIVE_CUBE,   {2.5f, 0.25f, -1.5f}, {2.0f, 0.5f, 1.0f});

    light(g, "Sun",       {0.0f, 8.0f, 0.0f},   aboutX(-0.9f), ENG_LIGHT_DIRECTIONAL, {1.0f, 1.0f, 1.0f}, 1.5f);
    light(g, "WarmPoint", {-0.8f, 2.2f, 0.8f},  {0, 0, 0, 1},  ENG_LIGHT_POINT, {1.0f, 0.55f, 0.25f}, 18.0f, 7.0f);
    light(g, "CoolPoint", {3.0f, 1.6f, 1.8f},   {0, 0, 0, 1},  ENG_LIGHT_POINT, {0.3f, 0.55f, 1.0f}, 12.0f, 6.0f);
    light(g, "Spot",      {0.0f, 4.0f, 2.5f},   aboutX(-1.0f), ENG_LIGHT_SPOT, {0.9f, 1.0f, 0.9f}, 25.0f, 10.0f,
          18.0f, 30.0f);

    // The camera the window is drawn from: primary by default, a dark clear.
    g.camera = spawn(g, "Player", g.fly.position, {1, 1, 1});
    const EngComponent c = engFindComponent(g.world, "core.Camera");
    engAddComponent(g.world, g.camera, c, nullptr, 0);
    EngCamera cam{};
    engGetComponent(g.world, g.camera, c, &cam, sizeof cam);
    cam.clear_color[0] = 0.05f; cam.clear_color[1] = 0.06f; cam.clear_color[2] = 0.09f; cam.clear_color[3] = 1.0f;
    engSetComponent(g.world, g.camera, c, &cam, sizeof cam);
}

bool down(EngWorld* w, const char* action) {
    EngActionState s = ENG_INIT(EngActionState);
    return engGetActionState(w, action, &s) == ENG_OK && s.held;
}
bool pressed(EngWorld* w, const char* action) {
    EngActionState s = ENG_INIT(EngActionState);
    return engGetActionState(w, action, &s) == ENG_OK && s.pressed;
}

void frame(void* user, EngEngine*) {
    Game& g = *static_cast<Game*>(user);
    EngTime t = ENG_INIT(EngTime);
    const float dt = engGetTime(g.world, &t) == ENG_OK ? t.delta_seconds : 1.0f / 60.0f;

    // Escape lets the mouse go (to reach other windows); a click takes it back.
    const bool captured = engIsCursorCaptured(g.world);
    if (captured && pressed(g.world, "ToggleCursor")) {
        engSetCursorCaptured(g.world, ENG_FALSE);
    } else if (!captured && pressed(g.world, "Fire")) {
        engSetCursorCaptured(g.world, ENG_TRUE);
        g.skipLook = true;
    }

    // Mouse look, in raw counts.
    float dx = 0.0f, dy = 0.0f;
    engReadLookDelta(g.world, &dx, &dy);
    if (engIsCursorCaptured(g.world) && !g.skipLook) {
        constexpr float kSens = 0.0025f;
        g.fly.yaw -= dx * kSens;     // right: look right
        g.fly.pitch -= dy * kSens;   // down: look down
        g.fly.pitch = std::fmax(-1.55f, std::fmin(1.55f, g.fly.pitch));
    }
    g.skipLook = false;

    // Fly: Move is WASD (x right, y forward), Jump rises.
    EngActionState move = ENG_INIT(EngActionState);
    engGetActionState(g.world, "Move", &move);
    const EngVec3 f = g.fly.forward(), r = g.fly.right();
    EngVec3 v{f.x * move.y + r.x * move.x, f.y * move.y + (down(g.world, "Jump") ? 1.0f : 0.0f),
              f.z * move.y + r.z * move.x};
    const float len = std::sqrt(v.x * v.x + v.y * v.y + v.z * v.z);
    if (len > 0.001f) {
        const float step = (down(g.world, "Sprint") ? 12.0f : 4.0f) * dt / len;
        g.fly.position = {g.fly.position.x + v.x * step, g.fly.position.y + v.y * step,
                          g.fly.position.z + v.z * step};
    }

    const EngTransform ct{g.fly.position, g.fly.rotation(), {1, 1, 1}};
    engSetComponent(g.world, g.camera, g.transform, &ct, sizeof ct);
}

}  // namespace

int main() {
    EngEngineDesc d = ENG_INIT(EngEngineDesc);
    d.api_version = ENG_API_VERSION;
    d.app_name = "sdk_sample_game";   // no project_path: code-first
    EngEngine* engine = nullptr;
    if (engCreateEngine(&d, &engine) != ENG_OK) { std::printf("%s\n", engGetLastErrorMessage()); return 1; }

    EngWindowDesc wd = ENG_INIT(EngWindowDesc);
    wd.title = "SDK Sample Game";
    EngWindow window = 0;
    Game g;
    if (engCreateWindow(engine, &wd, &window) != ENG_OK || engCreateWorld(engine, nullptr, &g.world) != ENG_OK) {
        std::printf("%s\n", engGetLastErrorMessage());
        engDestroyEngine(engine);
        return 1;
    }
    g.transform = engFindComponent(g.world, "core.Transform");
    buildScene(g);
    engSetCursorCaptured(g.world, ENG_TRUE);

    const EngResult r = engRun(engine, frame, &g);
    engDestroyWorld(g.world);
    engDestroyEngine(engine);
    return r == ENG_OK ? 0 : 1;
}
