// ── level.cpp — the grey box: an overrun town square at night ───────────────
//
// Built in code from the engine's primitives until the level art and cooked
// scenes arrive. Every solid thing is a static box body the size it is drawn,
// coloured by a material made in code (Looks, main.cpp).
#include "game.h"

namespace rotor {

namespace {

EngQuat mul(EngQuat a, EngQuat b) {
    return {a.w * b.x + a.x * b.w + a.y * b.z - a.z * b.y,
            a.w * b.y - a.x * b.z + a.y * b.w + a.z * b.x,
            a.w * b.z + a.x * b.y - a.y * b.x + a.z * b.w,
            a.w * b.w - a.x * b.x - a.y * b.y - a.z * b.z};
}

// A component with the engine's defaults, then changed: a value-initialised C
// struct is all zeros, not the defaults the editor gives.
template <class T, class Fn>
bool addDefaults(eng::Entity e, eng::Component<T> c, Fn change) {
    if (!ok(e.add(c), "add a component")) return false;
    eng::Result<T> v = e.get(c);
    if (!ok(v, "read a component's defaults")) return false;
    change(*v);
    return ok(e.set(c, *v), "set a component");
}

EngEntity lamp(Game& g, V3 at, float r, float gr, float b, float intensity, float range) {
    eng::Result<eng::Entity> e = g.world.createEntity("Lamp");
    if (!ok(e, "create a lamp")) return 0;
    e->add(g.transform, EngTransform{ev(at), {0, 0, 0, 1}, {1, 1, 1}});
    addDefaults(*e, g.light, [&](EngLight& l) {
        l.type = ENG_LIGHT_POINT;
        l.color = {r, gr, b};
        l.intensity = intensity;
        l.range = range;
    });
    block(g, {at.x, at.y * 0.5f, at.z}, {0.07f, at.y * 0.5f - 0.08f, 0.07f}, g.look.rust, "Lamp Post");
    if (eng::Result<eng::Entity> bulb = g.world.createEntity("Bulb"); bulb) {   // the bulb
        bulb->add(g.transform, EngTransform{ev(at), {0, 0, 0, 1}, {0.12f, 0.12f, 0.12f}});
        bulb->add(g.renderer, EngMeshRenderer{g.mesh.sphere, g.look.bulb});
    }
    return e->id();
}

}  // namespace

EngEntity block(Game& g, V3 at, V3 half, uint32_t material, const char* name) {
    eng::Result<eng::Entity> e = g.world.createEntity(name);
    if (!ok(e, "create a block")) return 0;
    // The cube primitive spans -1..1, so its scale is the half size; the body
    // fits the mesh (fit_to_mesh, a new body's default), so it is what is drawn.
    ok(e->add(g.transform, EngTransform{ev(at), {0, 0, 0, 1}, ev(half)}), "a block's transform");
    ok(e->add(g.renderer, EngMeshRenderer{g.mesh.cube, material}), "a block's mesh");
    addDefaults(*e, g.rigidBody, [](EngRigidBody& rb) { rb.body_type = ENG_BODY_STATIC; });
    return e->id();
}

bool buildLevel(Game& g) {
    // The square: 60 x 40, walled, with the street running east to west.
    if (!block(g, {0, -0.5f, 0}, {30, 0.5f, 20}, g.look.asphalt, "Ground")) return false;
    block(g, {0, 2, -20.5f}, {30.5f, 2, 0.5f}, g.look.brick, "Wall North");
    block(g, {0, 2, 20.5f}, {30.5f, 2, 0.5f}, g.look.brick, "Wall South");
    block(g, {-30.5f, 2, 0}, {0.5f, 2, 20}, g.look.brick, "Wall West");
    block(g, {30.5f, 2, 0}, {0.5f, 2, 20}, g.look.brick, "Wall East");

    // Houses along the north and south sides, a gap between each to slip through.
    const float houses[][4] = {   // x, z, half x, half z
        {-22, -14, 5, 4}, {-9, -15, 5, 3.5f}, {5, -14, 6, 4}, {20, -15, 5, 3.5f},
        {-21, 14, 6, 4}, {-6, 15, 4, 3.5f}, {9, 14, 6, 4}, {23, 15, 4, 3.5f},
    };
    for (const auto& h : houses) block(g, {h[0], 3, h[1]}, {h[2], 3, h[3]}, g.look.plaster, "House");

    // Wrecks in the street: cars, a toppled bus, crates to climb.
    block(g, {-12, 0.7f, -2}, {2.2f, 0.7f, 1}, g.look.rust, "Car");
    block(g, {6, 0.7f, 3}, {1, 0.7f, 2.2f}, g.look.rust, "Car");
    block(g, {16, 1.4f, -1}, {6, 1.4f, 1.3f}, g.look.rust, "Bus");
    block(g, {-3, 0.5f, 6}, {0.5f, 0.5f, 0.5f}, g.look.wood, "Crate");
    block(g, {-2, 0.5f, 6.2f}, {0.5f, 0.5f, 0.5f}, g.look.wood, "Crate");
    block(g, {-2.5f, 1.5f, 6.1f}, {0.5f, 0.5f, 0.5f}, g.look.wood, "Crate");
    block(g, {24, 0.6f, 6}, {0.6f, 0.6f, 0.6f}, g.look.wood, "Crate");

    // Moonlight, low and cold, and a few street lamps still burning.
    if (eng::Result<eng::Entity> moon = g.world.createEntity("Moon"); moon) {
        moon->add(g.transform, EngTransform{{0, 20, 0}, mul(yawQuat(-1.15f), pitchQuat(-0.7f)), {1, 1, 1}});
        addDefaults(*moon, g.light, [](EngLight& l) {
            l.type = ENG_LIGHT_DIRECTIONAL;
            l.color = {0.55f, 0.62f, 0.85f};
            l.intensity = 1.1f;
            l.cast_shadows = 1;
        });
    }
    lamp(g, {-18, 3.5f, -4.5f}, 1.0f, 0.72f, 0.4f, 12, 16);   // at the street's edge, off the spawn's line of sight
    lamp(g, {0, 3.5f, -6}, 1.0f, 0.72f, 0.4f, 12, 16);
    lamp(g, {14, 3.5f, 7}, 1.0f, 0.55f, 0.3f, 7, 12);   // dimmer, failing

    // The title's view: high in the south-west corner, down the street past
    // the lamps. Primary only while the title is up (main.cpp).
    if (eng::Result<eng::Entity> cam = g.world.createEntity("Title Camera"); cam) {
        const V3 from{-28.5f, 2.4f, 5.5f}, to{4, 0.8f, -3};
        const V3 d = to - from;
        const float yaw = yawOf(d), pitch = std::atan2(d.y, lengthXZ(d));
        cam->add(g.transform, EngTransform{ev(from), mul(yawQuat(yaw), pitchQuat(pitch)), {1, 1, 1}});
        if (ok(cam->add(g.camera), "the title camera")) {
            if (eng::Result<EngCamera> c = cam->get(g.camera); c) {
                c->fov_degrees = 55;
                c->near_plane = 0.1f;
                c->far_plane = 200;
                c->clear_color[0] = 0.07f; c->clear_color[1] = 0.085f; c->clear_color[2] = 0.13f; c->clear_color[3] = 1;
                c->is_primary = 0;
                cam->set(g.camera, *c);
            }
            g.titleCamera = cam->id();
        }
    }

    // Where the player and the zombies start: the markers an authored area
    // places too, read back by the module (module.cpp).
    if (eng::Result<eng::Entity> at = g.world.createEntity("Player Spawn"); at) {
        at->add(g.transform, EngTransform{{-26, 0.1f, 0}, {0, 0, 0, 1}, {1, 1, 1}});
        at->add(g.playerSpawn, PlayerSpawn{-90});   // facing east, down the street
    }
    const V3 zombies[] = {{-8, 0, 2}, {2, 0, -4}, {10, 0, 6}, {18, 0, 4}, {22, 0, -6}, {26, 0, 2}, {0, 0, 9}};
    for (const V3& z : zombies) {
        eng::Result<eng::Entity> at = g.world.createEntity("Zombie Spawn");
        if (!at) continue;
        at->add(g.transform, EngTransform{ev(z), {0, 0, 0, 1}, {1, 1, 1}});
        at->add(g.zombieSpawn, ZombieSpawn{1});
    }
    return true;
}

}  // namespace rotor
