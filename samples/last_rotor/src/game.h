// ── The Last Rotor — the game's shared state (WO-124) ──────────────────────
//
// A first-person escape on the public C API alone: <eng/engine.h>, through the
// engine's own C++ wrapper <eng/eng.hpp>. Nothing under src/ is included.
//
// The game is a module (eng_module.h, WO-126): one Game for each world, made
// at the world's start. The program links it in (main.cpp); a project names
// the same sources built as a shared library in project.json's "kits", and
// the editor runs it at Play (module.cpp).
//
// Gameplay runs as FIXED_UPDATE systems and reads intents (eng_input.h), so a
// step depends only on the world and the player's recorded input. The UI
// (ui.cpp) is per frame, on the engine's game UI where there is one.
#pragma once

#include <eng/eng.hpp>

#include <chrono>
#include <cmath>
#include <cstdint>
#include <vector>

namespace rotor {

// ── Small math: Y is up, the camera looks down -Z at yaw 0 ──────────────────
struct V3 { float x = 0, y = 0, z = 0; };
inline V3 v3(EngVec3 v) { return {v.x, v.y, v.z}; }
inline EngVec3 ev(V3 v) { return {v.x, v.y, v.z}; }
inline V3 operator+(V3 a, V3 b) { return {a.x + b.x, a.y + b.y, a.z + b.z}; }
inline V3 operator-(V3 a, V3 b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
inline V3 operator*(V3 a, float s) { return {a.x * s, a.y * s, a.z * s}; }
inline float lengthXZ(V3 a) { return std::sqrt(a.x * a.x + a.z * a.z); }
inline EngQuat yawQuat(float yaw) { return {0, std::sin(yaw * 0.5f), 0, std::cos(yaw * 0.5f)}; }
inline EngQuat pitchQuat(float pitch) { return {std::sin(pitch * 0.5f), 0, 0, std::cos(pitch * 0.5f)}; }
// Where yaw faces on the ground, and the view direction with pitch.
inline V3 flatForward(float yaw) { return {-std::sin(yaw), 0, -std::cos(yaw)}; }
inline V3 flatRight(float yaw) { return {std::cos(yaw), 0, -std::sin(yaw)}; }
inline V3 viewForward(float yaw, float pitch) {
    return {-std::sin(yaw) * std::cos(pitch), std::sin(pitch), -std::cos(yaw) * std::cos(pitch)};
}
// The yaw that faces along d on the ground.
inline float yawOf(V3 d) { return std::atan2(-d.x, -d.z); }

// ── Tuning ──────────────────────────────────────────────────────────────────
namespace tune {
constexpr float kEyeHeight      = 1.6f;
constexpr float kWalkSpeed      = 4.0f;
constexpr float kSprintFactor   = 1.7f;
constexpr float kJumpSpeed      = 5.0f;
constexpr float kLookRadians    = 0.0025f;   // per raw mouse count
constexpr float kPitchLimit     = 1.45f;
constexpr int   kMagazine       = 12;
constexpr int   kReserveStart   = 48;
constexpr float kFireInterval   = 0.16f;
constexpr float kReloadSeconds  = 1.4f;
constexpr float kWeaponRange    = 60.0f;
constexpr float kWeaponDamage   = 34.0f;
constexpr float kPlayerHealth   = 100.0f;
constexpr float kZombieHealth   = 100.0f;
constexpr float kZombieSpeed    = 2.2f;
constexpr float kZombieSight    = 18.0f;
constexpr float kZombieReach    = 1.3f;
constexpr float kZombieDamage   = 15.0f;
constexpr float kZombieCooldown = 1.0f;
}  // namespace tune

// ── Components the game registers ───────────────────────────────────────────
// Placed in a scene: where the player starts, facing yaw_degrees (0 looks down
// -Z, 90 down -X). A world with one is an authored area; a world with none
// gets the code-built town square (level.cpp).
struct PlayerSpawn { float yaw_degrees = 0; };
// Placed in a scene: `count` zombies rise here at each run.
struct ZombieSpawn { uint32_t count = 1; };

// Placed in a scene, on a sensor: walking into it leaves for the next area,
// the scene named here (street: assets/scenes/street.scene, cooked). The
// player takes his health, ammunition and kills with him.
struct Exit { char scene[64] = ""; };

// The player's state between steps, on his body: the game takes it at the
// start of its step and writes it at the end, so whatever reads the world (a
// test, a save) sees it, and what it writes the game takes. Never saved with
// a scene.
struct Survivor {
    float health = tune::kPlayerHealth;
    int32_t magazine = tune::kMagazine;
    int32_t reserve = tune::kReserveStart;
    int32_t kills = 0;
    uint32_t dead = 0;
};

// Runtime state, never saved with a scene.
struct Zombie {
    float health = tune::kZombieHealth;
    float cooldown = 0;     // seconds until it may strike again
    float yaw = 0;
    uint32_t chasing = 0;   // 1 while it has seen the player
};

// ── The game ────────────────────────────────────────────────────────────────
struct Player {
    EngEntity body = 0;     // the capsule (core.CharacterController); yaw on its Transform
    EngEntity camera = 0;   // its child at eye height; pitch on its Transform
    V3 spawn;
    float spawnYaw = 0;     // radians, from the PlayerSpawn
    float yaw = 0, pitch = 0;
    float health = tune::kPlayerHealth;
    int magazine = tune::kMagazine;
    int reserve = tune::kReserveStart;
    float fireCooldown = 0;
    float reloadLeft = 0;   // > 0 while reloading
    int kills = 0;
    bool dead = false;
};

struct Meshes { uint32_t cube = 0, plane = 0, sphere = 0; };   // headless too: nothing drawn, bounds kept
// Colours made in code (engCreateMaterial): no project needed, headless too.
struct Looks { uint32_t asphalt = 0, brick = 0, plaster = 0, rust = 0, wood = 0, skin = 0, rags = 0, bulb = 0; };

// The screen that is up. The title and the pause menu pause the simulation.
enum class Screen { Title, Playing, Paused, Dead };
struct UiState {
    bool available = false;   // a window and game UI in this build; false headless
    Screen screen = Screen::Playing;
    Screen shown = Screen::Playing;   // the screen the last frame built
    int sel = 0;              // the menu item selected
    bool quit = false;        // Quit was pressed
    float width = 0, height = 0;
    uint64_t lastKey = 0;     // what the last frame built showed (ui.cpp)
    float hurt = 0;           // 1 on a hit, fading: the red at the screen's edges
    float lastHealth = tune::kPlayerHealth;
    std::chrono::steady_clock::time_point lastFrame{};
    // The title's picture (assets/title.jpg), made into a UI image once. 0:
    // not made, or it failed, and the title shows the square instead.
    EngUiImage titleImage = 0;
    float titleAspect = 1;    // its width over its height
    bool titleTried = false;
};

struct Game {
    eng::World world;
    UiState ui;
    // A new run asked for (Try again, Restart, Play after Quit to title): done
    // in the next step, since a teleport is a step's command. It is not an
    // intent, so a take (the session recorded) replays up to it and no further.
    bool restart = false;
    bool played = false;   // the game has been played: the world is no longer as it started
    Meshes mesh;
    Looks look;
    eng::Component<EngTransform> transform;
    eng::Component<EngCamera> camera;
    eng::Component<EngLight> light;
    eng::Component<EngMeshRenderer> renderer;
    eng::Component<EngRigidBody> rigidBody;
    eng::Component<EngCharacterController> controller;
    eng::Component<EngCharacterState> characterState;
    eng::Component<Zombie> zombie;

    Player player;
    EngEntity titleCamera = 0;   // the title's view over the square; primary while the title is up
    eng::Component<PlayerSpawn> playerSpawn;
    eng::Component<ZombieSpawn> zombieSpawn;
    eng::Component<Exit> exit;
    eng::Component<Survivor> survivor;
    std::vector<V3> zombieSpawns;   // one entry per zombie, read from the ZombieSpawns
    std::vector<EngEntity> zombies;   // the living, and some just killed
    uint32_t fireBit = 0, jumpBit = 0, sprintBit = 0, reloadBit = 0, interactBit = 0;
    bool autoplay = false;   // --autoplay: a bot plays (smoke runs, the CI run)
    std::vector<eng::System> systems;
};

// module.cpp: the game as a module. The Game of a world it started, or NULL
// (a program that links the module in reads its Game here, for its UI).
const EngModuleDesc* rotorModule();
Game* gameOf(EngWorld* world);

// level.cpp: the grey box, its lights, and a PlayerSpawn and ZombieSpawns.
bool buildLevel(Game& g);
// Static geometry: a cube of half-size `half` at `at`, with a matching body.
EngEntity block(Game& g, V3 at, V3 half, uint32_t material, const char* name = nullptr);

// module.cpp: the next area. The scene named by an Exit replaces the area
// (engChangeScene); the player is put on its PlayerSpawn with what he
// carries, and its zombies rise. False, and nothing changed, if it does not
// load.
bool changeArea(Game& g, const char* scene);

// player.cpp
bool spawnPlayer(Game& g);
void declareIntents(Game& g);   // once he exists, at the world's start
void addPlayerSystems(Game& g);
void respawnPlayer(Game& g);
// The player's state to and from his rotor.Survivor (taken at the start of his
// step, written at its end and after a zombie's strike).
void takeSurvivor(Game& g);
void writeSurvivor(Game& g);

// ui.cpp: the screen that is up, built when it changed. A no-op without game UI.
void uiFrame(Game& g);
// After it: the pause, the mouse and the camera the screen asks for (ui.cpp).
void applyScreen(Game& g);
// The kit's libgui calls reach the engine's (module_entry.cpp): without them
// it builds no UI at all, so an engine that cannot show one never makes one.
inline bool& kitUi() { static bool on = false; return on; }

// zombies.cpp
EngEntity spawnZombie(Game& g, V3 at);
void addZombieSystems(Game& g);
void respawnZombies(Game& g);
// The weapon's ray hit this entity for `damage`: true if it was a zombie.
bool damageZombie(Game& g, EngEntity e, float damage);

// Logs a failed call once with its context; returns ok.
bool ok(EngResult r, const char* what);
template <class T> bool ok(const eng::Result<T>& r, const char* what) { return ok(r.code(), what); }

}  // namespace rotor

ENG_EDITOR_COMPONENT(rotor::PlayerSpawn, "rotor.PlayerSpawn",
              eng::field("yaw_degrees", &rotor::PlayerSpawn::yaw_degrees))
ENG_EDITOR_COMPONENT(rotor::ZombieSpawn, "rotor.ZombieSpawn",
              eng::field("count", &rotor::ZombieSpawn::count))
ENG_EDITOR_COMPONENT(rotor::Exit, "rotor.Exit",
                     eng::field("scene", &rotor::Exit::scene))
ENG_TRANSIENT_COMPONENT(rotor::Survivor, "rotor.Survivor",
                        eng::field("health", &rotor::Survivor::health),
                        eng::field("magazine", &rotor::Survivor::magazine),
                        eng::field("reserve", &rotor::Survivor::reserve),
                        eng::field("kills", &rotor::Survivor::kills),
                        eng::field("dead", &rotor::Survivor::dead))
ENG_TRANSIENT_COMPONENT(rotor::Zombie, "rotor.Zombie",
                        eng::field("health", &rotor::Zombie::health),
                        eng::field("cooldown", &rotor::Zombie::cooldown),
                        eng::field("yaw", &rotor::Zombie::yaw),
                        eng::field("chasing", &rotor::Zombie::chasing))
