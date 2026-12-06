// ── player.cpp — the first-person controller and the pistol ─────────────────
//
// One FIXED_UPDATE system reads the player's intent: the look turns the body
// (yaw) and the camera (pitch), Move walks, Jump and Sprint do what they say,
// Fire casts a ray from the eye and Reload refills the magazine.
#include "game.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <string>

namespace rotor {

namespace {

// Intents are recorded from the world's start: declared on the first step,
// the first moment a code-first program has a running simulation.
void declareIntents(Game& g) {
    EngWorld* w = g.world.get();
    ok(engDeclareIntentAction(w, "Fire", &g.fireBit), "declare Fire");
    ok(engDeclareIntentAction(w, "Jump", &g.jumpBit), "declare Jump");
    ok(engDeclareIntentAction(w, "Sprint", &g.sprintBit), "declare Sprint");
    ok(engDeclareIntentAction(w, "Reload", &g.reloadBit), "declare Reload");
    ok(engDeclareIntentAction(w, "Interact", &g.interactBit), "declare Interact");
    ok(engSetLocalController(w, g.player.body), "the player is this machine's");
    g.intentsDeclared = true;
}

V3 position(Game& g, EngEntity e) {
    eng::Result<EngTransform> t = g.world.entity(e).get(g.transform);
    return t ? v3(t->position) : V3{};
}

void setRotation(Game& g, EngEntity e, EngQuat q) {
    eng::Entity ent = g.world.entity(e);
    eng::Result<EngTransform> t = ent.get(g.transform);
    if (!t) return;
    t->rotation = q;
    ent.set(g.transform, *t);
}

void fire(Game& g) {
    Player& p = g.player;
    const V3 eye = position(g, p.body) + V3{0, tune::kEyeHeight, 0};
    const V3 dir = viewForward(p.yaw, p.pitch);
    // From just outside the player's own capsule (radius 0.3), which would
    // otherwise be the first thing the ray meets.
    const EngRay ray{ev(eye + dir * 0.35f), ev(dir), tune::kWeaponRange};
    EngRayHit hit{};
    if (!ok(engRaycast(g.world.get(), &ray, 1, &hit), "the shot")) return;
    --p.magazine;
    p.fireCooldown = tune::kFireInterval;
    if (hit.hit && damageZombie(g, hit.entity, tune::kWeaponDamage)) return;
}

void weapon(Game& g, const EngIntent& in, float dt) {
    Player& p = g.player;
    p.fireCooldown = std::max(0.0f, p.fireCooldown - dt);
    if (p.reloadLeft > 0) {
        p.reloadLeft -= dt;
        if (p.reloadLeft <= 0) {
            const int take = std::min(tune::kMagazine - p.magazine, p.reserve);
            p.magazine += take;
            p.reserve -= take;
            p.reloadLeft = 0;
        }
        return;
    }
    const bool wantsReload = (in.pressed & g.reloadBit) || (p.magazine == 0 && (in.pressed & g.fireBit));
    if (wantsReload && p.magazine < tune::kMagazine && p.reserve > 0) {
        p.reloadLeft = tune::kReloadSeconds;
        return;
    }
    if ((in.held & g.fireBit) && p.fireCooldown <= 0 && p.magazine > 0) fire(g);
}

// --autoplay: the intent a simple bot would give. It turns to the nearest
// zombie's chest, walks in until it is 8 m away, and fires once it is aimed.
void autoplayIntent(Game& g, EngIntent& in) {
    Player& p = g.player;
    const V3 eye = position(g, p.body) + V3{0, tune::kEyeHeight, 0};
    float best = 1e9f;
    V3 aim;
    for (EngEntity z : g.zombies) {
        if (!engIsEntityAlive(g.world.get(), z)) continue;
        const V3 chest = position(g, z) + V3{0, 1.1f, 0};
        const V3 d = chest - eye;
        const float dist = std::sqrt(d.x * d.x + d.y * d.y + d.z * d.z);
        if (dist < best) { best = dist; aim = d; }
    }
    in = ENG_INIT(EngIntent);
    if (best > 1e8f) return;
    const float wantYaw = yawOf(aim);
    const float wantPitch = std::atan2(aim.y, lengthXZ(aim));
    float dy = wantYaw - p.yaw;
    while (dy > 3.14159265f) dy -= 6.2831853f;
    while (dy < -3.14159265f) dy += 6.2831853f;
    // As mouse counts, at most a fast flick a step.
    in.look_dx = std::clamp(-dy / tune::kLookRadians, -40.0f, 40.0f);
    in.look_dy = std::clamp(-(wantPitch - p.pitch) / tune::kLookRadians, -40.0f, 40.0f);
    if (best > 8) in.move_y = 1;
    if (std::fabs(dy) < 0.03f) in.held |= g.fireBit;
    if (p.magazine == 0) in.pressed |= g.reloadBit;
    if (p.dead) in.pressed |= g.jumpBit;
}

}  // namespace

// The player's state from his body's rotor.Survivor, which whatever reads the
// world may have written since the last step.
void takeSurvivor(Game& g) {
    eng::Result<Survivor> s = g.world.entity(g.player.body).get(g.survivor);
    if (!s) return;
    Player& p = g.player;
    p.health = s->health;
    p.magazine = s->magazine;
    p.reserve = s->reserve;
    p.kills = s->kills;
    p.dead = s->dead != 0;
}

// And back, when it changed.
void writeSurvivor(Game& g) {
    const Player& p = g.player;
    const Survivor now{p.health, p.magazine, p.reserve, p.kills, p.dead ? 1u : 0u};
    eng::Entity body = g.world.entity(p.body);
    eng::Result<Survivor> was = body.get(g.survivor);
    if (was && was->health == now.health && was->magazine == now.magazine && was->reserve == now.reserve &&
        was->kills == now.kills && was->dead == now.dead)
        return;
    body.set(g.survivor, now);
}

namespace {

// The scene named by an Exit the player walked into in the last physics
// step, or empty.
std::string exitReached(Game& g) {
    EngWorld* w = g.world.get();
    const EngContact* c = nullptr;
    uint32_t n = 0;
    if (engGetContacts(w, &c, &n) != ENG_OK) return {};
    for (uint32_t i = 0; i < n; ++i) {
        if (c[i].kind != ENG_CONTACT_BEGAN) continue;
        const EngEntity other = c[i].self == g.player.body ? c[i].other : c[i].other == g.player.body ? c[i].self : 0;
        if (!other || !engIsEntityAlive(w, other)) continue;
        eng::Entity e = g.world.entity(other);
        if (!e.has(g.exit)) continue;
        if (eng::Result<Exit> x = e.get(g.exit); x) {
            x->scene[sizeof x->scene - 1] = 0;   // from a file: ended, whatever it held
            return x->scene;
        }
    }
    return {};
}

void playerStep(Game& g, const eng::Step& s) {
    if (!g.intentsDeclared) declareIntents(g);
    takeSurvivor(g);
    struct Write { Game& g; ~Write() { writeSurvivor(g); } } write{g};
    Player& p = g.player;
    if (!p.dead) {
        const std::string next = exitReached(g);
        if (!next.empty() && changeArea(g, next.c_str())) return;
    }
    EngIntent in = ENG_INIT(EngIntent);
    if (g.autoplay) autoplayIntent(g, in);
    else if (engGetIntent(g.world.get(), p.body, &in) != ENG_OK) return;   // none yet
    const float dt = (float)s.dt;

    if (g.restart || (p.dead && (in.pressed & g.jumpBit))) {   // Play, Try again, or Jump when dead
        g.restart = false;
        respawnPlayer(g);
        respawnZombies(g);
        return;
    }
    if (p.dead) return;

    p.yaw -= in.look_dx * tune::kLookRadians;
    p.pitch = std::clamp(p.pitch - in.look_dy * tune::kLookRadians, -tune::kPitchLimit, tune::kPitchLimit);
    setRotation(g, p.body, yawQuat(p.yaw));
    setRotation(g, p.camera, pitchQuat(p.pitch));

    // Move: x right, y forward, on the ground plane under the yaw.
    float mx = in.move_x, my = in.move_y;
    const float len = std::sqrt(mx * mx + my * my);
    if (len > 1) { mx /= len; my /= len; }
    const float speed = tune::kWalkSpeed * ((in.held & g.sprintBit) && my > 0 ? tune::kSprintFactor : 1.0f);
    const V3 v = (flatRight(p.yaw) * mx + flatForward(p.yaw) * my) * speed;
    ok(engMoveCharacter(g.world.get(), p.body, v.x, v.z), "walk");
    if (in.pressed & g.jumpBit) engJumpCharacter(g.world.get(), p.body, tune::kJumpSpeed);

    weapon(g, in, dt);
}

}  // namespace

bool spawnPlayer(Game& g) {
    Player& p = g.player;
    eng::Result<eng::Entity> body = g.world.createEntity("Player");
    if (!ok(body, "create the player")) return false;
    p.body = body->id();
    ok(body->add(g.transform, EngTransform{ev(p.spawn), yawQuat(p.yaw), {1, 1, 1}}), "the player's transform");
    if (!ok(body->add(g.controller), "the player's capsule")) return false;
    ok(body->add(g.survivor, Survivor{}), "what the player carries");

    eng::Result<eng::Entity> cam = g.world.createEntity("Player Camera");
    if (!ok(cam, "create the camera")) return false;
    p.camera = cam->id();
    ok(cam->add(g.transform, EngTransform{{0, tune::kEyeHeight, 0}, {0, 0, 0, 1}, {1, 1, 1}}), "the camera's transform");
    if (!ok(cam->add(g.camera), "the camera")) return false;
    if (eng::Result<EngCamera> c = cam->get(g.camera); c) {
        c->fov_degrees = 75;
        c->near_plane = 0.05f;
        c->far_plane = 200;
        c->clear_color[0] = 0.07f; c->clear_color[1] = 0.085f; c->clear_color[2] = 0.13f; c->clear_color[3] = 1;
        c->is_primary = 1;
        cam->set(g.camera, *c);
    }
    return ok(cam->setParent(*body), "the camera rides the player");
}

void respawnPlayer(Game& g) {
    Player& p = g.player;
    ok(engTeleport(g.world.get(), p.body, ev(p.spawn)), "back to the start");
    p.yaw = p.spawnYaw;
    p.pitch = 0;
    p.health = tune::kPlayerHealth;
    p.magazine = tune::kMagazine;
    p.reserve = tune::kReserveStart;
    p.fireCooldown = p.reloadLeft = 0;
    p.kills = 0;
    p.dead = false;
}

void addPlayerSystems(Game& g) {
    eng::SystemOptions o;
    o.name = "rotor.player";
    o.phase = ENG_PHASE_FIXED_UPDATE;
    g.systems.push_back(eng::System::every(g.world, o, [&g](const eng::Step& s) { playerStep(g, s); }));
    if (!g.systems.back()) ok(g.systems.back().error().code, "the player system");
}

}  // namespace rotor
