/* eng_components_test: the engine's own components and entity names, through
 * the C API, from C (WO-096 part 1).
 *
 * Plain C11 with only <eng/engine.h>. Each engine component eng_components.h
 * lists is found by name, starts with the engine's defaults, round-trips
 * through set and get and through a query's columns. A flag byte is stored as
 * 0 or 1, and an enum outside its values is refused with nothing changed.
 * Names are read into a buffer (cut short and asked for by length), set and
 * removed. A kit's component with an unknown flag is refused, and the same
 * name registered transient and not is refused naming both. Editor-addable
 * is not part of the component's identity, and never goes with transient. */
#include <eng/engine.h>

#include <math.h>
#include <stdio.h>
#include <string.h>

static int g_failures = 0;
#define CHECK(c, ...) do { if (!(c)) { printf("  FAIL  " __VA_ARGS__); printf("  (line %d: %s)\n", __LINE__, engGetLastErrorMessage()); ++g_failures; } \
                           else { printf("  ok    " __VA_ARGS__); printf("\n"); } } while (0)

static int approx(float a, float b) { return fabsf(a - b) < 1e-6f; }

int main(void) {
    setvbuf(stdout, NULL, _IONBF, 0);
    printf("eng_components_test (C)\n");

    EngEngineDesc ed = ENG_INIT(EngEngineDesc);
    ed.api_version = ENG_API_VERSION;
    ed.app_name = "eng_components_test";
    EngEngine* engine = NULL;
    EngWorld* world = NULL;
    CHECK(engCreateEngine(&ed, &engine) == ENG_OK && engCreateWorld(engine, NULL, &world) == ENG_OK, "an engine and its world");

    printf("-- found by name --\n");
    const EngComponent transform = engFindComponent(world, "core.Transform");
    const EngComponent camera = engFindComponent(world, "core.Camera");
    const EngComponent character = engFindComponent(world, "core.CharacterController");
    const EngComponent light = engFindComponent(world, "core.Light");
    const EngComponent mesh = engFindComponent(world, "core.MeshRenderer");
    CHECK(transform && camera && character && light && mesh, "core.Transform, Camera, CharacterController, Light, MeshRenderer");
    CHECK(engFindComponent(world, "core.Name") == 0 && strstr(engGetLastErrorMessage(), "engGetEntityName"),
          "core.Name is not a component here, and the message says where names are: %s", engGetLastErrorMessage());

    printf("-- the engine's defaults --\n");
    EngEntity e = 0;
    CHECK(engCreateEntity(world, "Player", &e) == ENG_OK, "an entity named Player");
    EngCamera cam;
    memset(&cam, 0xAB, sizeof cam);
    CHECK(engAddComponent(world, e, camera, NULL, 0) == ENG_OK && engGetComponent(world, e, camera, &cam, sizeof cam) == ENG_OK &&
          cam.projection == ENG_PROJECTION_PERSPECTIVE && approx(cam.fov_degrees, 60.0f) && approx(cam.ortho_size, 10.0f) &&
          approx(cam.near_plane, 0.1f) && approx(cam.far_plane, 1000.0f) && approx(cam.clear_color[3], 1.0f) && cam.is_primary == 1,
          "a camera: perspective, 60 degrees, 0.1 to 1000, primary");
    EngCharacterController cc;
    CHECK(engAddComponent(world, e, character, NULL, 0) == ENG_OK && engGetComponent(world, e, character, &cc, sizeof cc) == ENG_OK &&
          approx(cc.radius, 0.3f) && approx(cc.height, 1.8f) && approx(cc.max_slope_degrees, 45.0f) && approx(cc.step_height, 0.3f) &&
          approx(cc.mass, 70.0f) && approx(cc.gravity_scale, 1.0f) && cc.foot_offset == 0.0f,
          "a character controller: radius 0.3, height 1.8, 45 degrees");
    EngLight l;
    CHECK(engAddComponent(world, e, light, NULL, 0) == ENG_OK && engGetComponent(world, e, light, &l, sizeof l) == ENG_OK &&
          l.type == ENG_LIGHT_DIRECTIONAL && approx(l.color.x, 1.0f) && approx(l.intensity, 3.0f) && approx(l.range, 15.0f) &&
          approx(l.spot_inner_degrees, 25.0f) && approx(l.spot_outer_degrees, 35.0f) && l.cast_shadows == 0 &&
          l.use_temperature == 0 && approx(l.temperature_kelvin, 6500.0f),
          "a light: directional, white, intensity 3, 6500 K");
    EngMeshRenderer mr = {7, 7};
    CHECK(engAddComponent(world, e, mesh, NULL, 0) == ENG_OK && engGetComponent(world, e, mesh, &mr, sizeof mr) == ENG_OK &&
          mr.mesh == 0 && mr.material_override == 0, "a mesh renderer: no mesh, no override");
    EngTransform t;
    CHECK(engAddComponent(world, e, transform, NULL, 0) == ENG_OK && engGetComponent(world, e, transform, &t, sizeof t) == ENG_OK &&
          t.rotation.w == 1.0f && t.scale.x == 1.0f && t.position.x == 0.0f, "a transform: the identity, as before");

    printf("-- in and out --\n");
    l.type = ENG_LIGHT_POINT;
    l.color.y = 0.85f;
    l.cast_shadows = 7;   /* any nonzero is stored as 1 */
    EngLight lb;
    CHECK(engSetComponent(world, e, light, &l, sizeof l) == ENG_OK && engGetComponent(world, e, light, &lb, sizeof lb) == ENG_OK &&
          lb.type == ENG_LIGHT_POINT && approx(lb.color.y, 0.85f) && lb.cast_shadows == 1,
          "a point light set and read back, its shadow flag 7 stored as 1");
    l.type = 9;
    CHECK(engSetComponent(world, e, light, &l, sizeof l) == ENG_ERROR_INVALID_ARGUMENT && strstr(engGetLastErrorMessage(), "EngLightType"),
          "a light type outside its values is refused: %s", engGetLastErrorMessage());
    CHECK(engGetComponent(world, e, light, &lb, sizeof lb) == ENG_OK && lb.type == ENG_LIGHT_POINT, "and nothing changed");
    cam.projection = 2;
    CHECK(engSetComponent(world, e, camera, &cam, sizeof cam) == ENG_ERROR_INVALID_ARGUMENT, "so is a projection outside its values");
    {
        /* core.RigidBody (WO-096 part 3) */
        const EngComponent body = engFindComponent(world, "core.RigidBody");
        EngEntity crate = 0;
        EngRigidBody rb, rb2;
        engCreateEntity(world, "crate", &crate);
        CHECK(body && engAddComponent(world, crate, body, NULL, 0) == ENG_OK &&
                  engGetComponent(world, crate, body, &rb, sizeof rb) == ENG_OK && rb.body_type == ENG_BODY_DYNAMIC &&
                  rb.shape == ENG_SHAPE_BOX && rb.mass == 1.0f && rb.use_gravity == 1 && rb.half_extent.x == 0.5f &&
                  rb.half_height == 0.5f,
              "a rigid body: dynamic box, 1 kg, gravity, half extent 0.5");
        rb.body_type = ENG_BODY_STATIC;
        rb.shape = ENG_SHAPE_CAPSULE;
        rb.use_gravity = 9;
        CHECK(engSetComponent(world, crate, body, &rb, sizeof rb) == ENG_OK &&
                  engGetComponent(world, crate, body, &rb2, sizeof rb2) == ENG_OK && rb2.body_type == ENG_BODY_STATIC &&
                  rb2.shape == ENG_SHAPE_CAPSULE && rb2.use_gravity == 1,
              "a static capsule set and read back, its gravity flag 9 stored as 1");
        rb.shape = 3;
        CHECK(engSetComponent(world, crate, body, &rb, sizeof rb) == ENG_ERROR_INVALID_ARGUMENT &&
                  strstr(engGetLastErrorMessage(), "EngBodyShape"),
              "a shape outside its values is refused: %s", engGetLastErrorMessage());
        rb.shape = ENG_SHAPE_BOX;
        rb.body_type = 7;
        CHECK(engSetComponent(world, crate, body, &rb, sizeof rb) == ENG_ERROR_INVALID_ARGUMENT, "so is a body type");
        CHECK(engRemoveComponent(world, crate, body) == ENG_OK && !engHasComponent(world, crate, body), "and it is removed");
    }
    EngEntity other = 0;
    engCreateEntity(world, NULL, &other);
    EngCamera bad = cam;
    CHECK(engAddComponent(world, other, camera, &bad, sizeof bad) == ENG_ERROR_INVALID_ARGUMENT && !engHasComponent(world, other, camera),
          "and an add with one adds nothing");
    mr.mesh = 12;
    mr.material_override = 3;
    EngMeshRenderer mb;
    CHECK(engAddComponent(world, other, mesh, &mr, sizeof mr) == ENG_OK && engGetComponent(world, other, mesh, &mb, sizeof mb) == ENG_OK &&
          mb.mesh == 12 && mb.material_override == 3, "mesh handles copied from one entity to another");
    CHECK(engSetComponent(world, e, camera, &cam, 36) == ENG_ERROR_INVALID_ARGUMENT, "a set of the wrong size is refused");

    printf("-- a query's columns --\n");
    EngQueryTerm terms[2];
    memset(terms, 0, sizeof terms);
    terms[0].component = camera;
    terms[0].access = ENG_ACCESS_READ;
    terms[0].size = sizeof(EngCamera);
    terms[1].component = character;
    terms[1].access = ENG_ACCESS_WRITE;
    terms[1].size = sizeof(EngCharacterController);
    EngQueryDesc qd = ENG_INIT(EngQueryDesc);
    qd.terms = terms;
    qd.term_count = 2;
    EngQuery q = 0;
    CHECK(engCreateQuery(world, &qd, &q) == ENG_OK, "a query: Camera read, CharacterController written");
    EngQueryIter* it = NULL;
    EngQueryBatch b = ENG_INIT(EngQueryBatch);
    uint32_t rows = 0;
    CHECK(engQueryBegin(world, q, &it) == ENG_OK, "begun");
    while (engQueryNext(it, &b)) {
        const EngCamera* cs = (const EngCamera*)b.columns[0];
        EngCharacterController* ch = (EngCharacterController*)b.columns[1];
        for (uint32_t i = 0; i < b.count; ++i) {
            if (cs[i].is_primary) ch[i].foot_offset = 0.9f;
            ++rows;
        }
    }
    engQueryEnd(it);
    CHECK(rows == 1 && engGetComponent(world, e, character, &cc, sizeof cc) == ENG_OK && approx(cc.foot_offset, 0.9f),
          "one row, its foot offset written in place");
    engDestroyQuery(world, q);

    printf("-- names --\n");
    char buf[16];
    uint32_t len = 0;
    CHECK(engGetEntityName(world, e, buf, sizeof buf, &len) == ENG_OK && len == 6 && strcmp(buf, "Player") == 0,
          "the name it was made with");
    CHECK(engGetEntityName(world, e, NULL, 0, &len) == ENG_OK && len == 6, "its length alone");
    CHECK(engGetEntityName(world, e, buf, 4, &len) == ENG_OK && len == 6 && strcmp(buf, "Pla") == 0,
          "cut short to the capacity, terminated, the length saying so");
    CHECK(engSetEntityName(world, other, "PickupMedkit") == ENG_OK && engGetEntityName(world, other, buf, sizeof buf, &len) == ENG_OK &&
          strcmp(buf, "PickupMedkit") == 0 && engFindEntity(world, "PickupMedkit") == other, "set, read and found");
    CHECK(engSetEntityName(world, other, NULL) == ENG_OK && engGetEntityName(world, other, buf, sizeof buf, &len) == ENG_OK &&
          len == 0 && buf[0] == '\0' && engFindEntity(world, "PickupMedkit") == 0, "removed: \"\", and no longer found");
    CHECK(engGetEntityName(world, e, buf, sizeof buf, NULL) == ENG_ERROR_INVALID_ARGUMENT, "no out_length is refused");
    CHECK(engGetEntityName(world, e, NULL, 4, &len) == ENG_ERROR_INVALID_ARGUMENT, "a capacity without a buffer is refused");
    engDestroyEntity(world, other);
    CHECK(engGetEntityName(world, other, buf, sizeof buf, &len) == ENG_ERROR_STALE_HANDLE &&
          engSetEntityName(world, other, "x") == ENG_ERROR_STALE_HANDLE, "a destroyed entity's name is refused both ways");

    printf("-- a kit's component flags --\n");
    typedef struct Cooldown { float left; } Cooldown;
    const EngFieldDesc f[] = {{"left", ENG_FIELD_F32, 0, 1, 0}};
    EngComponentDesc d = ENG_INIT(EngComponentDesc);
    d.name = "test.Cooldown";
    d.size = sizeof(Cooldown);
    d.align = 4;
    d.fields = f;
    d.field_count = 1;
    d.flags = 1u << 7;
    EngComponent cd = 0;
    CHECK(engRegisterComponent(world, &d, &cd) == ENG_ERROR_INVALID_ARGUMENT && strstr(engGetLastErrorMessage(), "flags"),
          "an unknown flag is refused: %s", engGetLastErrorMessage());
    d.flags = ENG_COMPONENT_TRANSIENT;
    CHECK(engRegisterComponent(world, &d, &cd) == ENG_OK && cd, "transient, registered");
    d.flags = 0;
    EngComponent again = 0;
    CHECK(engRegisterComponent(world, &d, &again) == ENG_ERROR_REFUSED &&
              strstr(engGetLastErrorMessage(), "registered transient, now not"),
          "the same name without the flag is refused, naming both: %s", engGetLastErrorMessage());

    /* Editor-addable is how the editor lists it, not what it is (part 2). */
    d.name = "test.Armor";
    d.flags = ENG_COMPONENT_TRANSIENT | ENG_COMPONENT_EDITOR_ADDABLE;
    CHECK(engRegisterComponent(world, &d, &cd) == ENG_ERROR_INVALID_ARGUMENT && strstr(engGetLastErrorMessage(), "never saved"),
          "addable and transient together is refused: %s", engGetLastErrorMessage());
    d.flags = 0;
    EngComponent armor = 0, armor2 = 0, armor3 = 0;
    CHECK(engRegisterComponent(world, &d, &armor) == ENG_OK, "test.Armor, not addable");
    d.flags = ENG_COMPONENT_EDITOR_ADDABLE;
    CHECK(engRegisterComponent(world, &d, &armor2) == ENG_OK && armor2 == armor,
          "again, addable: the same component (one registrant saying so is enough)");
    d.flags = 0;
    CHECK(engRegisterComponent(world, &d, &armor3) == ENG_OK && armor3 == armor, "and again without: still the same");

    engDestroyWorld(world);
    engDestroyEngine(engine);
    printf(g_failures ? "\nFAILED: %d\n" : "\nall passed\n", g_failures);
    return g_failures ? 1 : 0;
}
