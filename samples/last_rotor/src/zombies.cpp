// ── zombies.cpp — the infected: see the player, close in, strike ────────────
//
// Each zombie is a character capsule with a rough body of primitives as its
// children. One FIXED_UPDATE system over rotor.Zombie: a zombie that sees the
// player (a ray from its head reaches the player's capsule) chases for good,
// along the navigation mesh where there is one and straight at the player
// where there is not, and strikes within reach.
#include "game.h"

#include <algorithm>

namespace rotor {

namespace {

void part(Game& g, eng::Entity parent, uint32_t mesh, uint32_t material, V3 at, V3 scale) {
    eng::Result<eng::Entity> e = g.world.createEntity();
    if (!e) return;
    e->add(g.transform, EngTransform{ev(at), {0, 0, 0, 1}, ev(scale)});
    e->add(g.renderer, EngMeshRenderer{mesh, material});
    e->setParent(parent);
}

bool sees(Game& g, V3 from, V3 to) {
    const V3 d = to - from;
    const float dist = std::sqrt(d.x * d.x + d.y * d.y + d.z * d.z);
    if (dist < 1e-3f || dist > tune::kZombieSight) return false;
    const V3 dir = d * (1.0f / dist);
    // From outside its own capsule, as the player's shot.
    const EngRay ray{ev(from + dir * 0.35f), ev(dir), dist};
    EngRayHit hit{};
    return engRaycast(g.world.get(), &ray, 1, &hit) == ENG_OK && hit.hit && hit.entity == g.player.body;
}

// Where to walk next towards the target: the path's next corner, or the target.
V3 steerTarget(Game& g, V3 from, V3 to) {
    if (!engNavReady(g.world.get())) return to;
    EngVec3 points[16];
    uint32_t n = 0;
    if (engNavFindPath(g.world.get(), ev(from), ev(to), points, 16, &n) != ENG_OK || n < 2) return to;
    return v3(points[1]);
}

void zombieStep(Game& g, const eng::Step& s, eng::Batch<eng::WriteMarked<EngTransform>, eng::WriteMarked<Zombie>>& b) {
    auto xf = b.template column<0>();
    auto zs = b.template column<1>();
    Player& p = g.player;
    eng::Result<EngTransform> pt = g.world.entity(p.body).get(g.transform);
    if (!pt) return;
    const V3 target = v3(pt->position);
    const float dt = (float)s.dt;
    for (uint32_t i = 0; i < b.count(); ++i) {
        if (zs[i].health <= 0) continue;
        const V3 at = v3(xf[i].position);
        const V3 toPlayer = target - at;
        const float dist = lengthXZ(toPlayer);
        Zombie& z = zs.write(i);
        z.cooldown = std::max(0.0f, z.cooldown - dt);
        if (!z.chasing && !p.dead && sees(g, at + V3{0, 1.6f, 0}, target + V3{0, 1.2f, 0})) z.chasing = 1;
        if (!z.chasing || p.dead) continue;

        if (dist > tune::kZombieReach) {
            const V3 next = steerTarget(g, at, target);
            V3 d = next - at;
            const float l = lengthXZ(d);
            if (l > 1e-3f) {
                d = d * (tune::kZombieSpeed / l);
                engMoveCharacter(g.world.get(), b.entities()[i], d.x, d.z);
                z.yaw = yawOf(d);
            }
        } else {
            z.yaw = yawOf(toPlayer);
            if (z.cooldown <= 0) {
                z.cooldown = tune::kZombieCooldown;
                p.health -= tune::kZombieDamage;
                if (p.health <= 0) {
                    p.health = 0;
                    p.dead = true;
                }
                writeSurvivor(g);   // the player's step has run: the next one takes this
            }
        }
        xf.write(i).rotation = yawQuat(z.yaw);   // the turn only: physics owns where it stands
    }
}

}  // namespace

EngEntity spawnZombie(Game& g, V3 at) {
    eng::Result<eng::Entity> e = g.world.createEntity("Zombie");
    if (!ok(e, "create a zombie")) return 0;
    Zombie z;
    z.yaw = yawOf(g.player.spawn - at);
    ok(e->add(g.transform, EngTransform{ev(at), yawQuat(z.yaw), {1, 1, 1}}), "a zombie's transform");
    if (!ok(e->add(g.controller), "a zombie's capsule")) return 0;
    ok(e->add(g.zombie, z), "rotor.Zombie");
    // Hunched body, head, and arms reaching forward (-Z is its front).
    part(g, *e, g.mesh.cube, g.look.rags, {0, 0.75f, 0}, {0.26f, 0.75f, 0.18f});
    part(g, *e, g.mesh.sphere, g.look.skin, {0, 1.62f, -0.06f}, {0.17f, 0.17f, 0.17f});
    part(g, *e, g.mesh.cube, g.look.skin, {-0.3f, 1.3f, -0.32f}, {0.06f, 0.06f, 0.32f});
    part(g, *e, g.mesh.cube, g.look.skin, {0.3f, 1.25f, -0.3f}, {0.06f, 0.06f, 0.32f});
    g.zombies.push_back(e->id());
    return e->id();
}

bool damageZombie(Game& g, EngEntity id, float damage) {
    eng::Entity e = g.world.entity(id);
    if (!e.has(g.zombie)) return false;
    eng::Result<Zombie> z = e.get(g.zombie);
    if (!z || z->health <= 0) return true;
    z->health -= damage;
    z->chasing = 1;   // shot: it knows where you are
    if (z->health <= 0) {
        ++g.player.kills;
        e.destroy();   // its parts go with it
        return true;
    }
    e.set(g.zombie, *z);
    return true;
}

void respawnZombies(Game& g) {
    for (EngEntity id : g.zombies)
        if (engIsEntityAlive(g.world.get(), id)) engDestroyEntity(g.world.get(), id);
    g.zombies.clear();
    for (const V3& at : g.zombieSpawns) spawnZombie(g, at);
}

void addZombieSystems(Game& g) {
    eng::Query<eng::WriteMarked<EngTransform>, eng::WriteMarked<Zombie>> q(g.world, g.transform, g.zombie);
    eng::SystemOptions o;
    o.name = "rotor.zombies";
    o.phase = ENG_PHASE_FIXED_UPDATE;
    o.runAfter = {"rotor.player"};
    g.systems.push_back(eng::System::over(g.world, q, o, [&g](const eng::Step& s, auto& b) { zombieStep(g, s, b); }));
    if (!g.systems.back()) ok(g.systems.back().error().code, "the zombie system");
}

}  // namespace rotor
