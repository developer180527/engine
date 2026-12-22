// ── eng_world — the world through the C API, over flecs (WO-073) ─────────────
//
// include/eng/eng_world.h is the contract; this is its implementation over the
// engine's flecs world. flecs is named here and nowhere in the header.
//
//   EngWorld      the engine's simulation world (one in this version)
//   EngEntity     the flecs id itself: it carries a generation, so a stale one
//                 is refused (ecs_is_alive); flecs' is 16 bits, so it aliases
//                 a new entity only after 65 536 reuses of its id ("never",
//                 as it said, was not so; eng_world.h says it)
//   EngComponent  an index into the world's component table, which lives in a
//                 world singleton (CapiComponents) so it, and the sim hash
//                 context it hands out, last exactly as long as the world
//   EngQueryIter* a token, never an address: a slot in this thread's table of
//                 iterations and a serial number, so one that has ended is
//                 refused (BUG-0133)
//   EngQuery      an index and a generation into this handle's query table
//   EngChangeStream  a components/change_stream.h stream id
//   EngBlob       an index and a generation into the world's BlobStore, which
//                 a world singleton (DynamicBlobsRef) keeps alive
//   EngSystem     an index and a generation into this handle's system table;
//                 the phases run from the plugin registry's two edges
//
// Every entry point catches every exception: none may cross a C boundary.
#include <eng/engine.h>
#include <eng/eng_world.h>

#include "capi/eng_internal.h"
#include "core/utf8.h"
#include "capi/eng_live.h"
#include "components/camera.h"
#include "components/change_stream.h"
#include "components/sim_random.h"
#include "components/timers.h"
#include "components/character_controller.h"
#include "components/character_state.h"
#include "components/collision_events.h"
#include "components/entity_id_util.h"
#include "components/light.h"
#include "components/made.h"
#include "components/mesh_renderer.h"
#include "components/name.h"
#include "components/prev_transform.h"
#include "components/rigid_body.h"
#include "components/transform_hierarchy.h"
#include "core/transform.h"
#include "core/logger.h"
#include "runtime/plugin.h"
#include "runtime/plugin_registry.h"
#include "runtime/runtime.h"
#include "runtime/scripting/script_host.h"
#include "runtime/sim_hash.h"
#include "scene/dynamic_schema.h"
#include "scene/entity_serializer.h"

#include <flecs.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <deque>
#include <memory>
#include <mutex>
#include <new>
#include <string>
#include <type_traits>
#include <unordered_map>
#include <vector>

// ── The engine components exposed as bytes: each C struct is the engine's ──
// Field by field, so a member reordered or retyped on either side fails here,
// where the engine is built, and never in a kit's memory.
#define ENG_SAME_FIELD(C, CF, E, EF)                                                    \
    static_assert(offsetof(C, CF) == offsetof(E, EF) && sizeof(C::CF) == sizeof(E::EF), \
                  #C "." #CF " is " #E "::" #EF "'s bytes")
#define ENG_SAME_SIZE(C, E)                                                              \
    static_assert(sizeof(C) == sizeof(E) && alignof(C) == alignof(E), #C " is " #E "'s bytes")
ENG_SAME_SIZE(EngTransform, Transform);
ENG_SAME_FIELD(EngTransform, position, Transform, position);
ENG_SAME_FIELD(EngTransform, rotation, Transform, rotation);
ENG_SAME_FIELD(EngTransform, scale, Transform, scale);
ENG_SAME_SIZE(EngCamera, Camera);
ENG_SAME_FIELD(EngCamera, projection, Camera, projection);
ENG_SAME_FIELD(EngCamera, fov_degrees, Camera, fov);
ENG_SAME_FIELD(EngCamera, ortho_size, Camera, orthoSize);
ENG_SAME_FIELD(EngCamera, near_plane, Camera, nearPlane);
ENG_SAME_FIELD(EngCamera, far_plane, Camera, farPlane);
ENG_SAME_FIELD(EngCamera, clear_color, Camera, clearColor);
ENG_SAME_FIELD(EngCamera, is_primary, Camera, isPrimary);
static_assert((int)ProjectionType::Perspective == ENG_PROJECTION_PERSPECTIVE &&
              (int)ProjectionType::Orthographic == ENG_PROJECTION_ORTHOGRAPHIC, "EngProjection is ProjectionType");
ENG_SAME_SIZE(EngCharacterController, CharacterController);
ENG_SAME_FIELD(EngCharacterController, radius, CharacterController, radius);
ENG_SAME_FIELD(EngCharacterController, height, CharacterController, height);
ENG_SAME_FIELD(EngCharacterController, max_slope_degrees, CharacterController, maxSlopeDeg);
ENG_SAME_FIELD(EngCharacterController, step_height, CharacterController, stepHeight);
ENG_SAME_FIELD(EngCharacterController, mass, CharacterController, mass);
ENG_SAME_FIELD(EngCharacterController, gravity_scale, CharacterController, gravityScale);
ENG_SAME_FIELD(EngCharacterController, foot_offset, CharacterController, footOffset);
ENG_SAME_SIZE(EngCharacterState, CharacterState);
ENG_SAME_FIELD(EngCharacterState, grounded, CharacterState, grounded);
ENG_SAME_SIZE(EngLight, Light);
ENG_SAME_FIELD(EngLight, type, Light, type);
ENG_SAME_FIELD(EngLight, color, Light, color);
ENG_SAME_FIELD(EngLight, intensity, Light, intensity);
ENG_SAME_FIELD(EngLight, range, Light, range);
ENG_SAME_FIELD(EngLight, spot_inner_degrees, Light, spotInner);
ENG_SAME_FIELD(EngLight, spot_outer_degrees, Light, spotOuter);
ENG_SAME_FIELD(EngLight, cast_shadows, Light, castShadows);
ENG_SAME_FIELD(EngLight, use_temperature, Light, useTemperature);
ENG_SAME_FIELD(EngLight, temperature_kelvin, Light, temperatureK);
static_assert((uint32_t)LightType::Directional == ENG_LIGHT_DIRECTIONAL && (uint32_t)LightType::Point == ENG_LIGHT_POINT &&
              (uint32_t)LightType::Spot == ENG_LIGHT_SPOT, "EngLightType is LightType");
ENG_SAME_SIZE(EngCollisionEvents, CollisionEvents);
ENG_SAME_FIELD(EngCollisionEvents, tick, CollisionEvents, tick);
ENG_SAME_FIELD(EngCollisionEvents, first, CollisionEvents, first);
ENG_SAME_FIELD(EngCollisionEvents, entered, CollisionEvents, entered);
ENG_SAME_FIELD(EngCollisionEvents, exited, CollisionEvents, exited);
ENG_SAME_SIZE(EngMeshRenderer, MeshRenderer);
ENG_SAME_FIELD(EngMeshRenderer, mesh, MeshRenderer, mesh);
ENG_SAME_FIELD(EngMeshRenderer, material_override, MeshRenderer, materialOverride);
ENG_SAME_SIZE(EngRigidBody, RigidBody);
ENG_SAME_FIELD(EngRigidBody, body_type, RigidBody, bodyType);
ENG_SAME_FIELD(EngRigidBody, shape, RigidBody, shape);
ENG_SAME_FIELD(EngRigidBody, mass, RigidBody, mass);
ENG_SAME_FIELD(EngRigidBody, restitution, RigidBody, restitution);
ENG_SAME_FIELD(EngRigidBody, friction, RigidBody, friction);
ENG_SAME_FIELD(EngRigidBody, use_gravity, RigidBody, useGravity);
ENG_SAME_FIELD(EngRigidBody, half_extent, RigidBody, halfExtent);
ENG_SAME_FIELD(EngRigidBody, radius, RigidBody, radius);
ENG_SAME_FIELD(EngRigidBody, half_height, RigidBody, halfHeight);
ENG_SAME_FIELD(EngRigidBody, fit_to_mesh, RigidBody, fitToMesh);
ENG_SAME_FIELD(EngRigidBody, center, RigidBody, center);
ENG_SAME_FIELD(EngRigidBody, sensor, RigidBody, sensor);
static_assert((uint32_t)PhysicsBodyType::Static == ENG_BODY_STATIC && (uint32_t)PhysicsBodyType::Kinematic == ENG_BODY_KINEMATIC &&
              (uint32_t)PhysicsBodyType::Dynamic == ENG_BODY_DYNAMIC, "EngBodyType is PhysicsBodyType");
static_assert((uint32_t)PhysicsShape::Box == ENG_SHAPE_BOX && (uint32_t)PhysicsShape::Sphere == ENG_SHAPE_SPHERE &&
              (uint32_t)PhysicsShape::Capsule == ENG_SHAPE_CAPSULE, "EngBodyShape is PhysicsShape");
#undef ENG_SAME_FIELD
#undef ENG_SAME_SIZE
static_assert(sizeof(EngEntity) == sizeof(flecs::entity_t), "an EngEntity is a flecs id");

namespace {
constexpr uint32_t kMaxComponentBytes = 16u << 20;   // eng_world.h: EngComponentDesc.size

EngResult fail(EngResult code, std::string msg) {
    engInternalSetError(std::move(msg));
    return code;
}
template <class R, class F>
R guard(R onError, F&& f) noexcept {
    try {
        return f();
    } catch (const std::bad_alloc&) {
        engInternalSetError("out of memory inside the engine");
    } catch (const std::exception& e) {
        engInternalSetError(std::string("internal error: ") + e.what());
    } catch (...) {
        engInternalSetError("internal error: an exception reached the C boundary");
    }
    return onError;
}

constexpr uint32_t kMaxTerms = 16;

// ── A handle's world ──
// Every world counts its queries from 1, so a handle kept from one world would
// name whatever another has in the same place (BUG-0151). So a world mixes its
// own mark into the top half of the handles it gives out, and takes it off
// again on the way in: another world's is then no handle of this one. 65 535
// marks, in the high bits, which a generation or an index does not reach in
// practice.
//
// A simulation's world has its seed's (WO-143): a replay, in any process, gives
// the numbers the take's game saw, and a table keyed by them goes through in
// the same order. The next free mark if another seed's world has had it, so two
// worlds' differ until all are used. A world not simulating has its own.
uint32_t newMark(const flecs::world& w, const char* what) {
    static std::mutex mutex;
    static std::unordered_map<uint32_t, uint64_t> had;   // mark -> whose
    static uint64_t serial = 0;
    const SimRandom* r = w.try_get<SimRandom>();
    const std::lock_guard<std::mutex> lock(mutex);
    const uint64_t who = SimRandom::derive(r ? r->seed : ++serial, r ? what : "no simulation");
    const uint32_t first = (uint32_t)(who % 0xFFFFu);
    for (uint32_t i = 0; i < 0xFFFFu; ++i) {
        const uint32_t m = (first + i) % 0xFFFFu + 1;
        if (had.try_emplace(m, who).first->second == who) return m << 16;
    }
    return (first + 1) << 16;
}

// One component the C API can name. Engine ones ("core.Transform") have no
// field list here: their schema is the engine's own.
struct CompEntry {
    std::string name;
    flecs::entity_t id = 0;
    uint32_t size = 0, align = 0, revision = 0, flags = 0;
    bool engine = false;
    // Who writes it, when only the engine does ("physics"): the C API reads
    // it and refuses every write, add and remove (WO-113). Null: anyone.
    const char* writtenBy = nullptr;
    // The sizes an engine component had in earlier versions. A field is only
    // ever appended, so an older size is the first bytes of today's: an older
    // kit reads and writes those, and never the rest.
    std::vector<uint32_t> olderSizes;
    // An engine component's check on bytes coming in (add, set): refuses an
    // enum outside its values and stores a flag byte as 0 or 1. Empty when
    // there is nothing to check.
    std::string (*admit)(uint8_t* bytes) = nullptr;
    std::vector<EntitySerde::DynamicField> fields;
    std::vector<uint8_t> defaults;   // size bytes
    std::vector<uint32_t> blobOffsets;   // the BLOB fields' offsets, in field order
    class BlobStore* blobs = nullptr;    // the world's, when blobOffsets is not empty
    std::vector<uint32_t> textFields;    // the FIXED_STRING fields, by index in `fields`
};

// ── The blob store ───────────────────────────────────────────────────────────
// Every blob of one world. A handle is (generation << 32) | (slot + 1); a freed
// slot's generation moves on, so an old handle is refused and never aliases a
// new blob. A slot whose generation would wrap is retired, never reused.
//
// Ownership is per field: `owners` maps (entity, component) to the handles its
// BLOB fields hold, in field order. reconcile() is the one place it changes:
// it runs on OnSet (every engAddComponent, engSetComponent and scene load),
// and on every row a query WRITE column handed out. OnRemove frees what the
// removed component held.
constexpr uint32_t kMaxBlobBytes = 16u << 20;

class BlobStore final : public EntitySerde::DynamicBlobStore {
public:
    explicit BlobStore(uint32_t mark) : m_firstGen(mark >> 1) {}   // where generations start: the world's mark
    struct Slot {
        std::vector<uint8_t> bytes;
        uint32_t gen = 0;
        bool live = false, held = false;
        flecs::entity_t entity = 0, component = 0;   // the holder, when held
    };

    bool bytes(uint64_t h, const uint8_t*& p, uint32_t& n) const override {
        const Slot* s = find(h);
        if (!s) return false;
        p = s->bytes.empty() ? nullptr : s->bytes.data();
        n = (uint32_t)s->bytes.size();
        return true;
    }
    uint64_t create(const uint8_t* p, uint32_t n) override {
        if (n > kMaxBlobBytes) return 0;
        uint32_t i;
        if (!m_free.empty()) { i = m_free.back(); m_free.pop_back(); }
        else { i = (uint32_t)m_slots.size(); m_slots.emplace_back(); m_slots[i].gen = m_firstGen; }
        Slot& s = m_slots[i];
        s.gen += 1;
        s.live = true;
        s.held = false;
        s.entity = s.component = 0;
        s.bytes.assign(p, p + (p ? n : 0));
        if (!p) s.bytes.assign(n, 0);
        ++m_live;
        return (uint64_t)s.gen << 32 | (uint64_t)(i + 1);
    }
    const Slot* find(uint64_t h) const {
        const uint32_t i = (uint32_t)h, gen = (uint32_t)(h >> 32);
        if (!i || i > m_slots.size()) return nullptr;
        const Slot& s = m_slots[i - 1];
        return s.live && s.gen == gen ? &s : nullptr;
    }
    Slot* find(uint64_t h) { return const_cast<Slot*>(static_cast<const BlobStore*>(this)->find(h)); }
    void free(uint64_t h) {
        Slot* s = find(h);
        if (!s) return;
        s->live = false;
        s->held = false;
        std::vector<uint8_t>().swap(s->bytes);
        --m_live;
        if (s->gen != 0xFFFFFFFFu) m_free.push_back((uint32_t)(h & 0xFFFFFFFFu) - 1);
    }
    size_t live() const { return m_live; }

    // The handles in the BLOB fields at `offsets` of (e, c)'s bytes become
    // what (e, c) holds. A handle it held and still holds stays; one nobody
    // holds is taken; one another field holds is copied, and the copy's
    // handle written into the field; anything else (0, freed, garbage) leaves
    // the field 0. What it held and no longer holds is freed.
    void reconcile(flecs::entity_t e, flecs::entity_t c, const std::vector<uint32_t>& offsets, uint8_t* bytes) {
        const Key k{e, c};
        auto found = m_owners.find(k);
        std::vector<uint64_t> old = found != m_owners.end() ? found->second : std::vector<uint64_t>();
        old.resize(offsets.size(), 0);
        std::vector<bool> kept(offsets.size(), false);
        std::vector<uint64_t> now(offsets.size(), 0);
        bool any = false;
        for (size_t f = 0; f < offsets.size(); ++f) {
            uint64_t h;
            std::memcpy(&h, bytes + offsets[f], 8);
            if (!h) continue;
            size_t j = 0;
            while (j < old.size() && !(old[j] == h && !kept[j])) ++j;
            if (j < old.size()) { kept[j] = true; now[f] = h; any = true; continue; }
            Slot* s = find(h);
            uint64_t mine = 0;
            if (s && !s->held) mine = h;
            else if (s) {
                const std::vector<uint8_t> copy = s->bytes;   // create() may move the slots
                mine = create(copy.data(), (uint32_t)copy.size());
            }
            if (Slot* m = mine ? find(mine) : nullptr) { m->held = true; m->entity = e; m->component = c; any = true; }
            std::memcpy(bytes + offsets[f], &mine, 8);
            now[f] = mine;
        }
        for (size_t j = 0; j < old.size(); ++j)
            if (old[j] && !kept[j]) free(old[j]);
        if (any) m_owners[k] = std::move(now);
        else if (found != m_owners.end()) m_owners.erase(k);
    }
    void released(flecs::entity_t e, flecs::entity_t c) {
        auto found = m_owners.find(Key{e, c});
        if (found == m_owners.end()) return;
        for (uint64_t h : found->second) free(h);
        m_owners.erase(found);
    }

private:
    struct Key {
        flecs::entity_t e, c;
        bool operator==(const Key& o) const { return e == o.e && c == o.c; }
    };
    struct KeyHash {
        size_t operator()(const Key& k) const { return std::hash<uint64_t>()(k.e * 0x9E3779B97F4A7C15ull ^ k.c); }
    };
    const uint32_t m_firstGen;
    std::vector<Slot> m_slots;
    std::vector<uint32_t> m_free;
    std::unordered_map<Key, std::vector<uint64_t>, KeyHash> m_owners;
    size_t m_live = 0;
};

// Bookkeeping set and read back at once (a component's registration, the blob store) runs
// with the world's deferral suspended: a kit system's scope, or a script's,
// would otherwise queue the set and the read find nothing (an abort in flecs).
struct Undeferred {
    flecs::world_t* w;
    bool was;
    explicit Undeferred(flecs::world_t* x) : w(x), was(ecs_is_deferred(x)) { if (was) ecs_defer_suspend(w); }
    ~Undeferred() { if (was) ecs_defer_resume(w); }
    Undeferred(const Undeferred&) = delete;
    Undeferred& operator=(const Undeferred&) = delete;
};

// The world's store, made on first use. A singleton keeps it, and each blob
// observer keeps it too, so it outlives every OnRemove of the world's end.
std::shared_ptr<BlobStore> blobsOf(flecs::world& w) {
    if (const EntitySerde::DynamicBlobsRef* r = w.try_get<EntitySerde::DynamicBlobsRef>())
        return std::static_pointer_cast<BlobStore>(r->store);
    const Undeferred undeferred(w.c_ptr());   // the first blob of a script's or system's scope is kept
    simhash::exemptId(w, w.component<EntitySerde::DynamicBlobsRef>(),
                      "C API bookkeeping — where blob bytes live; each blob is hashed through the field that holds it");
    auto store = std::make_shared<BlobStore>(newMark(w, "blobs"));
    w.set<EntitySerde::DynamicBlobsRef>({store});
    return store;
}

struct BlobWatch {
    std::shared_ptr<BlobStore> store;
    flecs::entity_t id;
    std::vector<uint32_t> offsets;
};
void onBlobEvent(ecs_iter_t* it) {
    if (ecs_is_fini(it->real_world)) return;   // the store goes with the world
    BlobWatch& bw = *static_cast<BlobWatch*>(it->ctx);
    if (it->event == EcsOnRemove) {
        for (int32_t i = 0; i < it->count; ++i) bw.store->released(it->entities[i], bw.id);
        return;
    }
    uint8_t* col = static_cast<uint8_t*>(ecs_field_w_size(it, (size_t)ecs_get_type_info(it->world, bw.id)->size, 0));
    const size_t stride = (size_t)ecs_get_type_info(it->world, bw.id)->size;
    for (int32_t i = 0; i < it->count; ++i)
        bw.store->reconcile(it->entities[i], bw.id, bw.offsets, col + (size_t)i * stride);
}
void watchBlobs(flecs::world& w, const CompEntry& c) {
    ecs_observer_desc_t d = {};
    d.query.terms[0].id = c.id;
    d.query.terms[0].src.id = EcsSelf;
    d.query.flags = EcsQueryMatchPrefab | EcsQueryMatchDisabled;
    d.events[0] = EcsOnSet;
    d.events[1] = EcsOnRemove;
    d.callback = &onBlobEvent;
    d.ctx = new BlobWatch{blobsOf(w), c.id, c.blobOffsets};
    d.ctx_free = [](void* p) { delete static_cast<BlobWatch*>(p); };
    ecs_observer_init(w.c_ptr(), &d);
}

// The world's table of C API components, as a singleton of that world: the
// sim hash keeps a pointer into it (std::deque never moves an element).
struct CapiComponents {
    uint32_t mark = 0;   // in each EngComponent of this world
    std::deque<CompEntry> comps;
};

// The sim hash of a C component: each field by type, so padding never counts.
void hashFields(flecs::entity, const void* p, const void* ctx, simhash::Digest& d) {
    const CompEntry& c = *static_cast<const CompEntry*>(ctx);
    const uint8_t* b = static_cast<const uint8_t*>(p);
    namespace dyn = EntitySerde::dyn;
    for (const EntitySerde::DynamicField& f : c.fields) {
        const uint8_t* q = b + f.offset;
        if (f.type == dyn::FixedString) {
            d.str(std::string_view(reinterpret_cast<const char*>(q), strnlen(reinterpret_cast<const char*>(q), f.count)));
            continue;
        }
        if (f.type == dyn::Blob) {   // its bytes, never its handle
            uint64_t h; std::memcpy(&h, q, 8);
            const uint8_t* bp = nullptr; uint32_t bn = 0;
            if (!h || !c.blobs || !c.blobs->bytes(h, bp, bn)) { d.u64(0); d.u64(0); continue; }
            d.u64(1); d.u64(bn);
            if (bn) d.bytes(bp, bn);
            continue;
        }
        const uint32_t n = f.count ? f.count : 1, vs = dyn::valueSize(f.type);
        for (uint32_t i = 0; i < n; ++i, q += vs) {
            if (const uint32_t fl = dyn::floatsOf(f.type)) {
                for (uint32_t k = 0; k < fl; ++k) { float v; std::memcpy(&v, q + 4 * k, 4); d.f32(v); }
            } else if (f.type == dyn::F64) {
                double v; std::memcpy(&v, q, 8); d.f64(v);
            } else {
                uint64_t v = 0; std::memcpy(&v, q, vs); d.u64(v);
            }
        }
    }
}

struct QueryEntry {
    ecs_query_t* q = nullptr;
    uint16_t gen = 0;
    uint32_t open = 0;                    // iterations between Begin and End
    bool ending = false;                  // destroyed: goes when its last iteration ends
    std::vector<EngAccess> access;        // per term
    std::vector<flecs::entity_t> ids;     // per term
    std::vector<uint32_t> sizes;          // per term
    std::vector<uint32_t> asked;          // per term: the caller's size, an older one when not sizes[i]
    std::vector<const CompEntry*> blobTerms;  // per term: the component when a WRITE column holds blobs
    std::vector<uint32_t> users;          // systems that run it (indices)
    const void* owner = nullptr;          // the C kit whose callback made it, or null
};

// ── Systems ──
struct SystemEntry {
    std::string name;
    EngPhase phase = 0;
    EngQuery query = 0;
    EngSystemFn fn = nullptr;
    void* user = nullptr;
    std::vector<std::string> after;
    uint64_t seq = 0;      // creation order
    uint16_t gen = 0;
    bool live = false;
    bool afterChecked = false;     // its run_after names looked at, once, at its first run
    const void* owner = nullptr;   // the C kit whose callback made it, or null
};
constexpr uint32_t kPhases = 4;

} // namespace

struct EngWorld : englive::Quarantined {
    // Who holds it: the program (engCreateWorld; engine set), and the C kits
    // a project loaded (kitHolders). One world per simulation world, gone
    // when the last lets go.
    EngEngine*      engine = nullptr;
    EngEngine*      host = nullptr;     // the engine the kits here were given
    EngineRuntime*  rt = nullptr;
    uint32_t        kitHolders = 0;
    // Kits that saw this world and are still loaded (engInternalRetainKitWorld):
    // their code may hold this pointer after the simulation stops, in a handle
    // a destructor ends at unload. The world then ENDS (w null, every call
    // refused) and is freed only when the last of them has unloaded.
    uint32_t        kitRefs = 0;
    flecs::world*   w = nullptr;   // null: the world has ended
    // Parents set while the world is deferred, not yet in flecs, for
    // engSetEntityParent's cycle and depth checks when no script host keeps
    // them (BUG-0236). Dropped once nothing is deferred.
    PendingParents  pendingParents;
    CapiComponents* table = nullptr;
    uint32_t        mark = 0;   // newMark (makeWorld): in each query, system and stream handle
    std::vector<QueryEntry> queries;
    std::vector<changes::StreamId> streams;
    std::vector<EngQueryIter*> open;        // iterations between Begin and End, in that order
    // Systems. A deque: creating one from inside a system moves nothing.
    std::deque<SystemEntry> systems;
    std::vector<uint32_t> order[kPhases];   // indices, in run order
    bool orderDirty[kPhases] = {};
    uint64_t nextSeq = 1;
    uint32_t running = 0;                   // phases running right now
    uint32_t runningSystem = UINT32_MAX;    // the slot whose function is running: not reused under it
    std::unique_ptr<IEnginePlugin> first, last;   // the plugin registry's edges
    // The C kit whose code runs right now (its callback, or a system it made):
    // what is created is its, and goes when it stops (engInternalDropOwned).
    const void* owner = nullptr;
    std::unordered_map<const void*, std::string> ownerNames;   // engInternalNameOwner
};

namespace {

struct Iter {
    EngQueryIter* token = nullptr;   // null: this slot is free
    EngWorld* world = nullptr;
    uint32_t query = 0;              // index
    ecs_iter_t it{};
    bool done = false, batch = false;
    bool system = false;             // a system's own: the engine moves and ends it
    std::vector<void*> cols;
    // A column in an older size: the batch's rows packed to it, as they were
    // handed out, and the world's own column they go back to.
    struct Packed { std::vector<uint8_t> rows, was; uint8_t* real = nullptr; };
    std::vector<Packed> packed;   // per term; empty when the query has none
};

// This thread's iterations. A world is used on one thread, so another thread's
// table never has them. A slot is reused, and its token is not: the serial
// moves on.
constexpr uint32_t kIterSlotBits = sizeof(uintptr_t) == 8 ? 16 : 8;
std::atomic<uintptr_t> g_iterSerial{0};
thread_local std::deque<Iter> t_iters;

Iter* newIter() {
    size_t i = 0;
    while (i < t_iters.size() && t_iters[i].token) ++i;
    if (i + 1 >= (uintptr_t(1) << kIterSlotBits)) return nullptr;
    if (i == t_iters.size()) t_iters.emplace_back();
    t_iters[i].token = reinterpret_cast<EngQueryIter*>(((g_iterSerial.fetch_add(1) + 1) << kIterSlotBits) | (i + 1));
    return &t_iters[i];
}
Iter* iterOf(EngQueryIter* token) {
    const uintptr_t slot = reinterpret_cast<uintptr_t>(token) & ((uintptr_t(1) << kIterSlotBits) - 1);
    if (!slot || slot > t_iters.size() || t_iters[slot - 1].token != token) return nullptr;
    return &t_iters[slot - 1];
}
// The iteration a program names; null, with the reason, when it has none.
Iter* checkIter(EngQueryIter* token, const char* call) {
    if (!token) { engInternalSetError("iter is NULL"); return nullptr; }
    Iter* it = iterOf(token);
    if (!it) engInternalSetError(std::string(call) + ": not an open iteration of this thread (it has ended)");
    return it;
}

flecs::world_t* raw(EngWorld* w) { return w->w->c_ptr(); }


EngResult checkWorld(EngWorld* w) {
    if (!w) return fail(ENG_ERROR_INVALID_ARGUMENT, "world is NULL");
    switch (englive::g_worlds.check(w)) {
    case englive::State::Live: return ENG_OK;
    case englive::State::WrongThread:
        return fail(ENG_ERROR_WRONG_THREAD, "a world is used only on the thread that made it");
    case englive::State::Unknown: break;
    }
    return fail(ENG_ERROR_STALE_HANDLE, "this world has ended: its simulation stopped, and what was made in it "
                                        "is gone (end a kit's handles in its on_world_stop)");
}
// Alive, and the program's to change: not a component, a system or anything
// else the engine keeps as an entity (BUG-0134).
EngResult checkOwnEntity(EngWorld* w, EngEntity e);
EngResult checkEntity(EngWorld* w, EngEntity e) {
    if (EngResult r = checkWorld(w); r != ENG_OK) return r;
    if (!e) return fail(ENG_ERROR_INVALID_ARGUMENT, "entity is 0");
    if (!ecs_is_valid(raw(w), e) || !ecs_is_alive(raw(w), e))
        return fail(ENG_ERROR_STALE_HANDLE, "entity " + std::to_string(e) + " has been destroyed");
    return ENG_OK;
}
EngResult checkOwnEntity(EngWorld* w, EngEntity e) {
    if (EngResult r = checkEntity(w, e); r != ENG_OK) return r;
    if (ScriptHost::isEngineEntity(flecs::entity(raw(w), e)))
        return fail(ENG_ERROR_REFUSED, "entity " + std::to_string(e) + " is the engine's own");
    return ENG_OK;
}
EngComponent compHandle(const EngWorld* w, size_t index) { return (EngComponent)(index + 1) ^ w->table->mark; }
CompEntry* comp(EngWorld* w, EngComponent c) {
    const uint32_t i = c ^ w->table->mark;
    if (!c || !i || i > w->table->comps.size()) return nullptr;
    return &w->table->comps[i - 1];
}
EngResult checkComp(EngWorld* w, EngComponent c, const CompEntry** out) {
    *out = comp(w, c);
    if (!*out) return fail(ENG_ERROR_INVALID_ARGUMENT, "component " + std::to_string(c) +
                                                       " is not registered in this world");
    return ENG_OK;
}
EngResult admit(const CompEntry& c, uint8_t* bytes) {
    if (!c.admit) return ENG_OK;
    const std::string why = c.admit(bytes);
    return why.empty() ? ENG_OK : fail(ENG_ERROR_INVALID_ARGUMENT, c.name + ": " + why);
}
// A FIXED_STRING field's text, up to its NUL or its end, is UTF-8 (WO-110):
// one that is not could not be saved. The first `size` bytes are looked at
// (an older kit's are fewer).
EngResult checkTextFields(const CompEntry& c, const uint8_t* bytes, uint32_t size) {
    for (uint32_t i : c.textFields) {
        const EntitySerde::DynamicField& f = c.fields[i];
        if (f.offset + f.count > size) continue;
        const char* p = reinterpret_cast<const char*>(bytes + f.offset);
        const size_t bad = utf8::firstBad(std::string_view(p, strnlen(p, f.count)));
        if (bad != utf8::npos)
            return fail(ENG_ERROR_INVALID_ARGUMENT, c.name + " field '" + f.name + "' is not UTF-8: byte " +
                                                    std::to_string(bad) + " cannot be there");
    }
    return ENG_OK;
}
EngResult checkSize(const CompEntry& c, uint32_t size) {
    if (size == c.size || std::find(c.olderSizes.begin(), c.olderSizes.end(), size) != c.olderSizes.end()) return ENG_OK;
    return fail(ENG_ERROR_INVALID_ARGUMENT, c.name + " is " + std::to_string(c.size) + " bytes; size was " + std::to_string(size) +
                                            (c.engine && size > c.size ? " (built for a newer engine?)" : ""));
}

template <class T>
CompEntry engineEntry(flecs::world& w, const char* name, std::string (*admit)(uint8_t*)) {
    static_assert(std::is_trivially_copyable_v<T>, "an engine component exposed as bytes is plain data");
    CompEntry c;
    c.name = name;
    c.id = w.id<T>();
    c.size = sizeof(T);
    c.align = alignof(T);
    c.engine = true;
    c.admit = admit;
    const T v{};
    c.defaults.resize(sizeof(T));
    std::memcpy(c.defaults.data(), &v, sizeof(T));
    return c;
}

CapiComponents* tableOf(flecs::world& w) {
    if (!w.has<CapiComponents>()) {
        simhash::exemptId(w, w.component<CapiComponents>(),
                          "C API bookkeeping — which component ids the C API names; never simulated");
        w.set<CapiComponents>({newMark(w, "components"), {}});
        // The engine components this version exposes as bytes
        // (eng_components.h). Defaults are each type's own.
        auto& comps = w.get_mut<CapiComponents>().comps;
        // A pose of NaN, an infinity or beyond 1e9 poisons every matrix
        // below it and the physics: refused, as the scripts' calls were
        // (BUG-0128, BUG-0237).
        comps.push_back(engineEntry<Transform>(w, "core.Transform", [](uint8_t* b) -> std::string {
            float f[10];
            std::memcpy(f, b, sizeof f);
            static_assert(sizeof(EngTransform) == sizeof f, "position, rotation, scale: ten floats");
            for (float v : f)
                if (!std::isfinite(v) || std::fabs(v) > ScriptHost::kMaxMagnitude)
                    return "a position, rotation or scale that is NaN, infinite or beyond 1e9";
            return {};
        }));
        comps.push_back(engineEntry<Camera>(w, "core.Camera", [](uint8_t* b) -> std::string {
            auto* c = reinterpret_cast<EngCamera*>(b);
            if (c->projection > ENG_PROJECTION_ORTHOGRAPHIC)
                return "projection " + std::to_string(c->projection) + " is not an EngProjection";
            c->is_primary = c->is_primary ? 1 : 0;
            return {};
        }));
        comps.push_back(engineEntry<CharacterController>(w, "core.CharacterController", nullptr));
        comps.push_back(engineEntry<Light>(w, "core.Light", [](uint8_t* b) -> std::string {
            auto* l = reinterpret_cast<EngLight*>(b);
            if (l->type > ENG_LIGHT_SPOT) return "type " + std::to_string(l->type) + " is not an EngLightType";
            l->cast_shadows = l->cast_shadows ? 1 : 0;
            l->use_temperature = l->use_temperature ? 1 : 0;
            return {};
        }));
        comps.push_back(engineEntry<MeshRenderer>(w, "core.MeshRenderer", nullptr));
        comps.push_back(engineEntry<RigidBody>(w, "core.RigidBody", [](uint8_t* b) -> std::string {
            auto* r = reinterpret_cast<EngRigidBody*>(b);
            if (r->body_type > ENG_BODY_DYNAMIC) return "body_type " + std::to_string(r->body_type) + " is not an EngBodyType";
            if (r->shape > ENG_SHAPE_CAPSULE) return "shape " + std::to_string(r->shape) + " is not an EngBodyShape";
            r->use_gravity = r->use_gravity ? 1 : 0;
            r->fit_to_mesh = r->fit_to_mesh ? 1 : 0;
            r->sensor = r->sensor ? 1 : 0;
            return {};
        }));
        comps.back().olderSizes.push_back(44);   // before center (WO-124)
        // Appended (WO-052): the ones before keep their ids. Written by
        // physics; engGetEntityContacts checks it against the stream, so a
        // kit that writes it gets fewer records, never a bad pointer.
        comps.push_back(engineEntry<CollisionEvents>(w, "core.CollisionEvents", nullptr));
        comps.back().writtenBy = "physics";
        comps.push_back(engineEntry<CharacterState>(w, "core.CharacterState", [](uint8_t* b) -> std::string {
            auto* c = reinterpret_cast<EngCharacterState*>(b);
            c->grounded = c->grounded ? 1 : 0;
            return {};
        }));
        comps.back().writtenBy = "physics";
        // One that grows: append the field to both structs, and here
        //   comps.back().olderSizes.push_back(<its size before>);
    }
    return &w.get_mut<CapiComponents>();
}

// A field list is checked as a whole: known types, inside the component,
// no two fields sharing a byte, names present and distinct.
EngResult checkFields(const EngComponentDesc& d, std::vector<EntitySerde::DynamicField>& out) {
    namespace dyn = EntitySerde::dyn;
    if (d.field_count && !d.fields) return fail(ENG_ERROR_INVALID_ARGUMENT, "field_count is not zero but fields is NULL");
    std::vector<std::pair<uint32_t, uint32_t>> spans;
    for (uint32_t i = 0; i < d.field_count; ++i) {
        const EngFieldDesc& f = d.fields[i];
        const std::string where = std::string(d.name) + " field " + std::to_string(i);
        if (!f.name || !*f.name) return fail(ENG_ERROR_INVALID_ARGUMENT, where + " has no name");
        if (EngResult r = engInternalCheckText(f.name, (where + "'s name").c_str()); r != ENG_OK) return r;
        if (f.reserved) return fail(ENG_ERROR_INVALID_ARGUMENT, where + " ('" + f.name + "'): reserved must be zero");
        if (f.type == ENG_FIELD_ASSET)
            return fail(ENG_ERROR_UNSUPPORTED, where + " ('" + f.name + "'): ASSET fields are not in this version");
        if (f.type == ENG_FIELD_BLOB && f.count > 1)
            return fail(ENG_ERROR_INVALID_ARGUMENT, where + " ('" + f.name + "'): a BLOB field is one handle (count 0 or 1)");
        const uint32_t vs = dyn::valueSize(f.type);
        if (!vs || f.type > ENG_FIELD_BLOB)
            return fail(ENG_ERROR_INVALID_ARGUMENT, where + " ('" + f.name + "'): unknown field type " + std::to_string(f.type));
        const uint32_t count = f.count ? f.count : 1;
        if (f.type == ENG_FIELD_FIXED_STRING && count < 2)
            return fail(ENG_ERROR_INVALID_ARGUMENT, where + " ('" + f.name + "'): a FIXED_STRING needs count >= 2 (bytes, NUL included)");
        const uint64_t end = (uint64_t)f.offset + (uint64_t)vs * count;
        if (end > d.size)
            return fail(ENG_ERROR_INVALID_ARGUMENT, where + " ('" + f.name + "') ends at byte " + std::to_string(end) +
                        ", past the component's " + std::to_string(d.size));
        for (const auto& [a, b] : spans)
            if (f.offset < b && end > a)
                return fail(ENG_ERROR_INVALID_ARGUMENT, where + " ('" + f.name + "') overlaps another field");
        for (const auto& o : out)
            if (o.name == f.name) return fail(ENG_ERROR_INVALID_ARGUMENT, where + ": '" + f.name + "' is named twice");
        spans.emplace_back(f.offset, (uint32_t)end);
        out.push_back({f.name, f.type, f.offset, count});
    }
    return ENG_OK;
}

bool sameSchema(const CompEntry& c, const EngComponentDesc& d, const std::vector<EntitySerde::DynamicField>& fields,
                const std::vector<uint8_t>& defaults, std::string& why) {
    if (c.engine) { why = "it is the engine's own"; return false; }
    if (c.size != d.size || c.align != d.align) {
        why = "registered as " + std::to_string(c.size) + " bytes aligned " + std::to_string(c.align) +
              ", now " + std::to_string(d.size) + " aligned " + std::to_string(d.align);
        return false;
    }
    if (c.revision != d.revision) {
        why = "registered at revision " + std::to_string(c.revision) + ", now " + std::to_string(d.revision);
        return false;
    }
    // Transient changes what is saved, so it must agree. Editor-addable is how
    // the editor lists it, not what it is: one registrant saying so is enough.
    if ((c.flags ^ d.flags) & ENG_COMPONENT_TRANSIENT) {
        why = std::string("registered ") + (c.flags & ENG_COMPONENT_TRANSIENT ? "transient" : "not transient") +
              ", now " + (d.flags & ENG_COMPONENT_TRANSIENT ? "transient" : "not");
        return false;
    }
    if (c.fields.size() != fields.size()) {
        why = "registered with " + std::to_string(c.fields.size()) + " fields, now " + std::to_string(fields.size());
        return false;
    }
    for (size_t i = 0; i < fields.size(); ++i) {
        const auto& a = c.fields[i];
        const auto& b = fields[i];
        if (a.name != b.name || a.type != b.type || a.offset != b.offset || a.count != b.count) {
            why = "field " + std::to_string(i) + " was '" + a.name + "' (type " + std::to_string(a.type) +
                  ", offset " + std::to_string(a.offset) + ", count " + std::to_string(a.count) + "), now '" +
                  b.name + "' (type " + std::to_string(b.type) + ", offset " + std::to_string(b.offset) +
                  ", count " + std::to_string(b.count) + ")";
            return false;
        }
    }
    if (c.defaults != defaults) { why = "its defaults differ"; return false; }
    return true;
}

// What a world keeps of its run-time components for the scene schemas: name
// to flecs id (scene/dynamic_schema.h). The schema is the process's; the id is
// this world's.
EntitySerde::DynamicComponentIds& dynamicIdsOf(flecs::world& w) {
    if (!w.has<EntitySerde::DynamicComponentIds>()) {
        simhash::exemptId(w, w.component<EntitySerde::DynamicComponentIds>(),
                          "C API bookkeeping — which flecs id each C component has in this world; never simulated");
        w.set<EntitySerde::DynamicComponentIds>({});
    }
    return w.get_mut<EntitySerde::DynamicComponentIds>();
}

// Scene data kept for `c` while this world had not registered it (an
// unknown component: a scene loaded before the kit started, as every
// snapshot Play does) becomes the component now, read as a load reads it.
void adoptKept(flecs::world& w, const CompEntry& c) {
    const EntitySerde::ComponentSchema* s = EntitySerde::schemas().byName(c.name);
    if (!s) return;
    std::vector<std::pair<flecs::entity, std::string>> kept;
    w.query_builder<const UnknownComponents>().build().each([&](flecs::entity e, const UnknownComponents& u) {
        if (auto it = u.blobs.find(c.name); it != u.blobs.end()) kept.emplace_back(e, it->second);
    });
    for (auto& [e, text] : kept) {
        UnknownComponents& u = e.get_mut<UnknownComponents>();
        u.blobs.erase(c.name);
        if (u.blobs.empty()) e.remove<UnknownComponents>();
        const nlohmann::json value = nlohmann::json::parse(text, nullptr, false);
        if (value.is_discarded()) continue;
        EntitySerde::SerdeContext ctx;
        ctx.mode = EntitySerde::SerdeMode::Memory;
        const bool own = EntitySerde::beginEntityRefs(ctx);
        EntitySerde::loadComponentJson(e, *s, value, ctx);
        EntitySerde::endEntityRefs(ctx, w, own);
    }
}

// A run-time component into world w's table, as engRegisterComponent checked
// it: the flecs component, its blobs, its sim hash, its scene schema, and the
// scene data this world kept for it. False, with why, when the scene schemas
// refuse it.
bool installComponent(flecs::world& w, CompEntry c, std::string& why) {
    // The flecs component: plain bytes, no hooks. Named for diagnostics
    // only; the C API finds it through this table, never by flecs path.
    ecs_entity_t id = ecs_new(w.c_ptr());
    ecs_set_name(w.c_ptr(), id, c.name.c_str());
    ecs_component_desc_t cd{};
    cd.entity = id;
    cd.type.size = (ecs_size_t)c.size;
    cd.type.alignment = (ecs_size_t)c.align;
    ecs_component_init(w.c_ptr(), &cd);
    c.id = id;
    if (!c.blobOffsets.empty()) c.blobs = blobsOf(w).get();
    CapiComponents* t = tableOf(w);
    t->comps.push_back(std::move(c));
    const CompEntry& kept = t->comps.back();
    if (!w.has<EntitySerde::DynamicLayouts>()) {
        simhash::exemptId(w, w.component<EntitySerde::DynamicLayouts>(),
                          "C API bookkeeping — what each component's bytes mean; never simulated");
        w.set<EntitySerde::DynamicLayouts>({});
    }
    w.get_mut<EntitySerde::DynamicLayouts>().byName[kept.name] = std::make_shared<const EntitySerde::DynamicLayout>(
        EntitySerde::DynamicLayout{kept.name, kept.id, kept.size, kept.fields, kept.defaults});
    // Blob fields own their blobs: taken on every set, freed on remove.
    if (!kept.blobOffsets.empty()) watchBlobs(w, kept);
    // Simulation state: a kit's component is gameplay unless it says
    // otherwise, and a hash over each field never reads padding.
    simhash::declareIdWithContext(w, flecs::entity(w, id), hashFields, &kept);
    // Saved and loaded with scenes, field by field, under its name. The
    // registry is the process's: an identical schema again is a no-op.
    // A transient one is runtime state, and never reaches a scene.
    if (kept.flags & ENG_COMPONENT_TRANSIENT) return true;
    if (!EntitySerde::schemas().add(EntitySerde::dynamicSchema(kept.name, kept.revision, kept.size, kept.fields, kept.defaults))) {
        why = "could not be added to the scene schemas (see the log)";
        return false;
    }
    dynamicIdsOf(w).byName.emplace_back(kept.name, id);
    adoptKept(w, kept);
    return true;
}

QueryEntry* queryOf(EngWorld* w, EngQuery q) {
    const uint32_t i = q & 0xFFFFu, gen = (q ^ w->mark) >> 16;
    if (!q || i == 0 || i > w->queries.size()) return nullptr;
    QueryEntry& e = w->queries[i - 1];
    return (e.q && e.gen == gen && !e.ending) ? &e : nullptr;
}

void markRows(EngWorld* w, flecs::entity_t id, const EngEntity* es, uint32_t n) {
    if (changes::Streams* s = changes::Streams::of(raw(w)); s && s->watching(id))
        s->changed(id, es, n);
}

// The batch a query handed out is done with: every row of a WRITE column
// holding blob fields is reconciled, as a set would be (no OnSet fires for a
// write in place). Costs nothing for a query that writes no blob component.
void settleBatch(Iter* it) {
    if (!it->batch) return;
    it->batch = false;
    const QueryEntry& qe = it->world->queries[it->query - 1];
    for (size_t i = 0; i < it->packed.size(); ++i) {
        Iter::Packed& p = it->packed[i];
        if (!p.real || qe.access[i] == ENG_ACCESS_READ) { p.real = nullptr; continue; }
        // Only a row it changed goes back: one left alone may have been set
        // meanwhile by a call.
        const size_t n = qe.asked[i];
        for (int32_t r = 0; r < it->it.count; ++r)
            if (std::memcmp(&p.rows[r * n], &p.was[r * n], n) != 0)
                std::memcpy(p.real + (size_t)r * qe.sizes[i], &p.rows[r * n], n);
        p.real = nullptr;
    }
    for (size_t i = 0; i < qe.blobTerms.size(); ++i) {
        const CompEntry* c = qe.blobTerms[i];
        if (!c || !it->cols[i]) continue;
        uint8_t* col = static_cast<uint8_t*>(it->cols[i]);
        for (int32_t r = 0; r < it->it.count; ++r)
            c->blobs->reconcile(it->it.entities[r], c->id, c->blobOffsets, col + (size_t)r * c->size);
    }
}

// ── Systems: order ──
// The live systems of `phase`, plus `extra` (index into w->systems, or -1),
// sorted by creation order and moved only as run_after requires: of the
// systems whose predecessors have all run, the earliest created goes next.
// A name not created yet has no edge. On a cycle, `cycle` names it and the
// result is empty.
std::vector<uint32_t> sortPhase(EngWorld* w, EngPhase phase, int64_t extra, std::string* cycle) {
    std::vector<uint32_t> nodes;
    for (uint32_t i = 0; i < w->systems.size(); ++i)
        if ((w->systems[i].live || (int64_t)i == extra) && w->systems[i].phase == phase) nodes.push_back(i);
    // total: each system has its own seq.
    std::sort(nodes.begin(), nodes.end(), [&](uint32_t a, uint32_t b) { return w->systems[a].seq < w->systems[b].seq; });
    const size_t n = nodes.size();
    if (std::all_of(nodes.begin(), nodes.end(), [&](uint32_t i) { return w->systems[i].after.empty(); })) return nodes;
    std::vector<std::vector<size_t>> preds(n);   // positions in nodes
    for (size_t a = 0; a < n; ++a)
        for (const std::string& name : w->systems[nodes[a]].after)
            for (size_t b = 0; b < n; ++b)
                if (w->systems[nodes[b]].name == name) preds[a].push_back(b);
    std::vector<bool> done(n, false);
    std::vector<uint32_t> out;
    out.reserve(n);
    for (size_t round = 0; round < n; ++round) {
        size_t pick = n;
        for (size_t a = 0; a < n && pick == n; ++a) {
            if (done[a]) continue;
            bool ready = true;
            for (size_t b : preds[a]) ready = ready && done[b];
            if (ready) pick = a;
        }
        if (pick == n) break;
        done[pick] = true;
        out.push_back(nodes[pick]);
    }
    if (out.size() == n) return out;
    if (cycle) {
        // Walk predecessors among what is left until a system repeats.
        size_t at = 0;
        while (done[at]) ++at;
        std::vector<size_t> path;
        std::vector<int> seen(n, -1);
        while (seen[at] < 0) {
            seen[at] = (int)path.size();
            path.push_back(at);
            for (size_t b : preds[at]) if (!done[b]) { at = b; break; }
        }
        std::string text;
        for (size_t k = path.size(); k-- > (size_t)seen[at];) text += w->systems[nodes[path[k]]].name + " -> ";
        *cycle = text + w->systems[nodes[path.back()]].name;
    }
    return {};
}

// ── Iterations ──
Iter* beginIter(EngWorld* w, QueryEntry& qe, uint32_t query, bool system) {
    Iter* it = newIter();
    if (!it) return nullptr;
    it->world = w;
    it->query = query;
    it->done = it->batch = false;
    it->system = system;
    it->cols.assign(qe.ids.size(), nullptr);
    it->packed.clear();
    w->open.push_back(it->token);
    ecs_defer_begin(raw(w));   // structural changes wait for End
    it->it = ecs_query_iter(raw(w), qe.q);
    ++qe.open;
    return it;
}
bool nextBatch(Iter* it, EngQueryBatch* out) {
    if (it->done) return false;
    EngWorld* w = it->world;
    QueryEntry& qe = w->queries[it->query - 1];
    settleBatch(it);
    for (;;) {
        if (!ecs_query_next(&it->it)) { it->done = true; return false; }
        if (it->it.count) break;
    }
    const uint32_t n = (uint32_t)it->it.count;
    for (size_t i = 0; i < qe.ids.size(); ++i) {
        const EngAccess a = qe.access[i];
        if (a == ENG_ACCESS_WITH || a == ENG_ACCESS_WITHOUT) { it->cols[i] = nullptr; continue; }
        it->cols[i] = ecs_field_w_size(&it->it, qe.sizes[i], (int8_t)i);
        if (qe.asked[i] != qe.sizes[i]) {
            it->packed.resize(qe.ids.size());
            Iter::Packed& p = it->packed[i];
            p.real = static_cast<uint8_t*>(it->cols[i]);
            p.rows.resize((size_t)n * qe.asked[i]);
            for (uint32_t r = 0; r < n; ++r) std::memcpy(&p.rows[(size_t)r * qe.asked[i]], p.real + (size_t)r * qe.sizes[i], qe.asked[i]);
            if (a != ENG_ACCESS_READ) p.was = p.rows;
            it->cols[i] = p.rows.data();
        }
        // ENG_ACCESS_WRITE: the whole column counts as changed.
        if (a == ENG_ACCESS_WRITE) markRows(w, qe.ids[i], it->it.entities, n);
    }
    EngQueryBatch b{};
    b.struct_size = out->struct_size;
    b.count = n;
    b.entities = it->it.entities;
    b.columns = it->cols.data();
    std::memcpy(out, &b, std::min<size_t>(out->struct_size, sizeof b));
    it->batch = true;
    return true;
}
void endIter(Iter* it) {
    EngWorld* w = it->world;
    settleBatch(it);
    if (!it->done) ecs_iter_fini(&it->it);
    QueryEntry& qe = w->queries[it->query - 1];
    if (qe.open) --qe.open;
    const bool gone = qe.ending && !qe.open;
    const uint32_t query = it->query;
    for (size_t i = w->open.size(); i-- > 0;)
        if (w->open[i] == it->token) { w->open.erase(w->open.begin() + (std::ptrdiff_t)i); break; }
    it->token = nullptr;
    it->world = nullptr;
    ecs_defer_end(raw(w));     // the queued structural changes apply here
    if (gone) {
        QueryEntry& ended = w->queries[query - 1];   // found again: the changes may have grown the list
        ecs_query_fini(ended.q);
        ended.q = nullptr;
        ended.ending = false;
    }
}

// ── Systems: running a phase ──
void stopSystem(EngWorld* w, uint32_t idx) {
    SystemEntry& s = w->systems[idx];
    s.live = false;
    w->orderDirty[s.phase] = true;
    if (QueryEntry* qe = queryOf(w, s.query))
        qe->users.erase(std::remove(qe->users.begin(), qe->users.end(), idx), qe->users.end());
}
// One call of a system. What it leaves behind cannot break the next: an
// exception stops that system (it would leave the engine's frame half done),
// and an iteration it did not end is ended (BUG-0133, BUG-0135).
// It may end itself and make another while it runs: what follows is about it
// only while it is still live, so a successor is never stopped for it
// (BUG-0162). Its slot is not reused while it runs (engCreateSystem skips
// runningSystem), so its name is still there afterwards without a copy: a
// copy was one allocation per system per step for a long name (BUG-0175).
void runSystem(EngWorld* w, uint32_t idx, EngSystemFn fn, const EngSystemContext* ctx, const EngQueryBatch* b) {
    const size_t open = w->open.size();
    const uint16_t gen = w->systems[idx].gen;
    struct Mark {
        EngWorld* w; uint32_t was;
        Mark(EngWorld* w_, uint32_t i) : w(w_), was(w_->runningSystem) { w->runningSystem = i; }
        ~Mark() { w->runningSystem = was; }
    } mark(w, idx);
    const std::string threw = engInternalThrown([&] { fn(ctx, b); });
    const bool same = w->systems[idx].live && w->systems[idx].gen == gen;
    const std::string& name = w->systems[idx].name;
    if (!threw.empty()) {
        // Blamed on what made it (WO-107): the kit, not the phase it ran in.
        const auto by = w->ownerNames.find(w->systems[idx].owner);
        const std::string of = by == w->ownerNames.end() ? std::string() : " of " + by->second;
        LOG_ERROR("EngWorld", "system '%s'%s threw %s: it is stopped", name.c_str(), of.c_str(), threw.c_str());
        if (same) stopSystem(w, idx);
    }
    if (engInternalCloseIterations(w, open) && threw.empty())
        LOG_ERROR("EngWorld", "system '%s' left a query iteration open (engQueryEnd it)", name.c_str());
}
void runPhase(EngWorld* w, EngPhase phase, double dt) {
    if (w->orderDirty[phase]) {
        w->order[phase] = sortPhase(w, phase, -1, nullptr);
        w->orderDirty[phase] = false;
    }
    if (w->order[phase].empty()) return;
    const std::vector<uint32_t> order = w->order[phase];   // a system may create or destroy systems
    EngineRuntime* rt = w->rt;
    struct Running {
        EngWorld* w;
        explicit Running(EngWorld* w_) : w(w_) { ++w->running; }
        ~Running() { --w->running; }
    } running(w);
    for (uint32_t idx : order) {
        if (!w->systems[idx].live) continue;
        // A run_after name no system has, at the system's first run: said once,
        // as a mistyped name would otherwise do nothing in silence (WO-113).
        if (!w->systems[idx].afterChecked) {
            w->systems[idx].afterChecked = true;
            for (const std::string& a : w->systems[idx].after) {
                bool known = false;
                for (const SystemEntry& o : w->systems) known = known || (o.live && o.name == a);
                if (!known)
                    LOG_WARN("EngWorld", "system '%s': its run_after names '%s', and no system has that name (yet)",
                             w->systems[idx].name.c_str(), a.c_str());
            }
        }
        const SystemEntry& s = w->systems[idx];
        const uint16_t gen = s.gen;
        auto stillLive = [&] { return w->systems[idx].live && w->systems[idx].gen == gen; };
        EngSystemContext ctx{};
        ctx.struct_size = sizeof ctx;
        ctx.delta_seconds = dt;
        ctx.tick = rt ? rt->simulationTicks() : 0;
        ctx.world = w;
        ctx.user = s.user;
        const EngSystemFn fn = s.fn;
        struct OwnerScope {
            EngWorld* w; const void* was;
            OwnerScope(EngWorld* w_, const void* o) : w(w_), was(w_->owner) { w->owner = o; }
            ~OwnerScope() { w->owner = was; }
        } scope(w, s.owner);
        if (!s.query) { runSystem(w, idx, fn, &ctx, nullptr); continue; }
        QueryEntry* qe = queryOf(w, s.query);
        Iter* it = qe ? beginIter(w, *qe, s.query & 0xFFFFu, true) : nullptr;
        if (!it) {
            LOG_ERROR("EngWorld", "system '%s' could not run its query", s.name.c_str());
            continue;
        }
        ctx.iter = it->token;
        EngQueryBatch b{};
        b.struct_size = sizeof b;
        while (stillLive() && nextBatch(it, &b)) runSystem(w, idx, fn, &ctx, &b);
        endIter(it);
    }
}

// The plugin registry's edges: the first runs FIXED_UPDATE (each step) and
// UPDATE (each frame) before every kit; the last runs POST_PHYSICS (each step,
// after the physics module wrote its contacts) and LATE_UPDATE after all.
class PhaseEdge final : public IEnginePlugin {
public:
    PhaseEdge(EngWorld* w, bool first) : m_w(w), m_first(first) {}
    const char* name() const override { return m_first ? "eng.world (first edge)" : "eng.world (last edge)"; }
    const char* version() const override { return "1"; }
    void onAttach(RuntimeContext&) override {}
    void onDetach() override {}
    void onSimulationStart(flecs::world&) override {}
    void onSimulationStop() override {}
    void onUpdate(flecs::world& gw, float) override {
        if (m_first && gw.c_ptr() == raw(m_w)) runPhase(m_w, ENG_PHASE_FIXED_UPDATE, 1.0 / 60.0);   // kSimDt, exactly
    }
    void onPostPhysics(flecs::world& gw) override {
        if (!m_first && gw.c_ptr() == raw(m_w)) runPhase(m_w, ENG_PHASE_POST_PHYSICS, 1.0 / 60.0);
    }
    void onFrame(flecs::world& gw, float dt) override {
        if (gw.c_ptr() == raw(m_w)) runPhase(m_w, m_first ? ENG_PHASE_UPDATE : ENG_PHASE_LATE_UPDATE, dt);
    }
private:
    EngWorld* m_w;
    bool m_first;
};

EngSystem systemHandle(const EngWorld* w, uint32_t i) { return (((EngSystem)w->systems[i].gen << 16) | (EngSystem)(i + 1)) ^ w->mark; }
SystemEntry* systemOf(EngWorld* w, EngSystem h, uint32_t* index = nullptr) {
    const uint32_t i = h & 0xFFFFu, gen = (h ^ w->mark) >> 16;
    if (!i || i > w->systems.size()) return nullptr;
    SystemEntry& s = w->systems[i - 1];
    if (!s.live || s.gen != gen) return nullptr;
    if (index) *index = i - 1;
    return &s;
}
BlobStore* storeOf(EngWorld* w) {
    const EntitySerde::DynamicBlobsRef* r = w->w->try_get<EntitySerde::DynamicBlobsRef>();
    return r ? static_cast<BlobStore*>(r->store.get()) : nullptr;
}

} // namespace

uint64_t engInternalComponentId(EngWorld* w, EngComponent c) {
    const CompEntry* ce = w ? comp(w, c) : nullptr;
    return ce ? ce->id : 0;
}

void engInternalAddOlderSize(EngWorld* w, EngComponent c, uint32_t size) {
    if (CompEntry* ce = w ? comp(w, c) : nullptr) ce->olderSizes.push_back(size);
}

namespace {
// The C world of each simulation world, while someone holds it.
std::unordered_map<flecs::world_t*, EngWorld*>& worlds() {
    static std::unordered_map<flecs::world_t*, EngWorld*> m;
    return m;
}

EngWorld* makeWorld(EngineRuntime* rt, flecs::world& fw) {
    auto w = std::make_unique<EngWorld>();
    w->rt = rt;
    w->w = &fw;
    w->mark = newMark(fw, "world");
    w->table = tableOf(fw);
    w->first = std::make_unique<PhaseEdge>(w.get(), true);
    w->last = std::make_unique<PhaseEdge>(w.get(), false);
    rt->plugins().setEdges(w->first.get(), w->last.get());
    worlds()[fw.c_ptr()] = w.get();
    if (!englive::g_worlds.add(w.get()))
        LOG_ERROR("EngWorld", "%u worlds are in use: every call on this one will be refused", englive::Registry::kMax);
    return w.release();
}

// Nobody runs in it any more: everything it holds in the flecs world goes,
// and so does the pointer to that world, which every call checks. Freed now,
// or when the last kit that saw it has unloaded.
void destroyIfUnheld(EngWorld* w) {
    if (w->engine || w->kitHolders || !w->w) return;
    engInternalCloseIterations(w, 0);
    englive::g_worlds.remove(w);
    w->rt->plugins().setEdges(nullptr, nullptr);
    for (QueryEntry& q : w->queries)
        if (q.q) ecs_query_fini(q.q);
    if (changes::Streams* s = changes::Streams::of(raw(w)))
        for (changes::StreamId id : w->streams) s->unsubscribe(id);
    worlds().erase(raw(w));
    w->queries.clear();
    w->streams.clear();
    w->systems.clear();
    for (auto& o : w->order) o.clear();
    w->first.reset();
    w->last.reset();
    w->table = nullptr;
    w->w = nullptr;
    if (!w->kitRefs) delete w;
}
} // namespace

// The program lets go (engDestroyWorld, engDestroyEngine, a failed create).
void engInternalDestroyWorld(EngWorld* w) {
    if (!w) return;
    w->engine = nullptr;
    destroyIfUnheld(w);
}

EngineRuntime* engInternalWorldRuntime(EngWorld* w) { return w ? w->rt : nullptr; }
flecs::world* engInternalWorldFlecs(EngWorld* w) { return w ? w->w : nullptr; }
EngResult engInternalCheckEntity(EngWorld* w, EngEntity e) { return checkEntity(w, e); }
EngResult engInternalCheckOwnEntity(EngWorld* w, EngEntity e) { return checkOwnEntity(w, e); }
EngResult engInternalCheckWorld(EngWorld* w) { return checkWorld(w); }

size_t engInternalOpenIterations(EngWorld* w) { return w ? w->open.size() : 0; }
bool engInternalCloseIterations(EngWorld* w, size_t keep) {
    if (!w || w->open.size() <= keep) return false;
    while (w->open.size() > keep) {   // the newest first, as they nest
        Iter* it = iterOf(w->open.back());
        if (it) endIter(it);
        else w->open.pop_back();
    }
    return true;
}

void engInternalSetWorldHost(EngWorld* w, EngEngine* host) { if (w) w->host = host; }

EngWorld* engInternalAcquireKitWorld(EngineRuntime* rt, flecs::world& fw) {
    auto it = worlds().find(fw.c_ptr());
    EngWorld* w = it != worlds().end() ? it->second : makeWorld(rt, fw);
    ++w->kitHolders;
    return w;
}

void engInternalReleaseKitWorld(EngWorld* w) {
    if (!w || !w->kitHolders) return;
    --w->kitHolders;
    destroyIfUnheld(w);
}

void engInternalRetainKitWorld(EngWorld* w) {
    if (w) ++w->kitRefs;
}

void engInternalForgetKitWorld(EngWorld* w) {
    if (!w || !w->kitRefs) return;
    if (--w->kitRefs == 0 && !w->w) delete w;
}

bool engInternalWorldBusy(EngWorld* w) { return w && (w->running || !w->open.empty()); }

const void* engInternalSetOwner(EngWorld* w, const void* owner) {
    const void* was = w->owner;
    w->owner = owner;
    return was;
}

const void* engInternalOwner(EngWorld* w) { return w ? w->owner : nullptr; }

void engInternalNameOwner(EngWorld* w, const void* owner, const std::string& name) {
    if (w && owner) w->ownerNames[owner] = name;
}

uint32_t engInternalDropOwned(EngWorld* w, const void* owner) {
    uint32_t n = 0;
    for (uint32_t i = 0; i < w->systems.size(); ++i) {
        if (!w->systems[i].live || w->systems[i].owner != owner) continue;
        stopSystem(w, i);
        ++n;
    }
    for (QueryEntry& q : w->queries)
        if (q.q && q.owner == owner && !q.open) { ecs_query_fini(q.q); q.q = nullptr; ++n; }
    if (flecs::world* fw = engInternalWorldFlecs(w))
        if (Timers* t = fw->try_get_mut<Timers>()) n += t->dropOwned(owner);
    w->ownerNames.erase(owner);
    return n;
}

extern "C" {

// ── The world ────────────────────────────────────────────────────────────────
EngResult engCreateWorld(EngEngine* engine, const EngWorldDesc* desc, EngWorld** out) {
    return guard<EngResult>(ENG_ERROR_INTERNAL, [&]() -> EngResult {
        if (!out) return fail(ENG_ERROR_INVALID_ARGUMENT, "out is NULL");
        *out = nullptr;
        if (EngResult r = engInternalCheckEngine(engine); r != ENG_OK) return r;
        if (desc) {
            if (desc->struct_size < sizeof(uint32_t)) return fail(ENG_ERROR_INVALID_ARGUMENT, "desc has no struct_size (start it with ENG_INIT)");
            EngWorldDesc d{};
            std::memcpy(&d, desc, std::min<size_t>(desc->struct_size, sizeof d));
            if (d.reserved) return fail(ENG_ERROR_INVALID_ARGUMENT, "reserved must be zero");
            // 1/60: EngineRuntime::kSimDt, the one step this version runs.
            // Written so NaN fails too (BUG-0116).
            if (d.fixed_step_seconds != 0.0 && !(std::fabs(d.fixed_step_seconds - 1.0 / 60.0) <= 1e-9))
                return fail(ENG_ERROR_UNSUPPORTED, "this version runs one fixed step, 1/60 s; fixed_step_seconds was " +
                                                   std::to_string(d.fixed_step_seconds));
        }
        if (EngResult r = engInternalFrameIsYours(engine, "engCreateWorld"); r != ENG_OK) return r;
        if (engInternalInModuleCall(engine))
            return fail(ENG_ERROR_REFUSED, "engCreateWorld refused: called from a module's callback");
        EngWorld*& slot = engInternalWorldSlot(engine);
        if (slot) return fail(ENG_ERROR_UNSUPPORTED, "this version has one world, and its handle is held "
                                                     "(engDestroyWorld it first)");
        EngineRuntime* rt = engInternalRuntime(engine);
        if (!rt) return ENG_ERROR_UNSUPPORTED;   // the message is the start's
        // The project's C kits may hold this simulation's world already: the
        // program shares it.
        auto it = worlds().find(rt->simWorld().c_ptr());
        EngWorld* w = it != worlds().end() ? it->second : makeWorld(rt, rt->simWorld());
        w->engine = engine;
        slot = w;
        // A window and now a world: the renderer behind the contract is made
        // over it here, before any module's on_world_start, so a UI begun
        // there or before the first step is drawn (WO-099).
        if (rt->contractRendererPending()) {
            std::string why;
            if (!rt->attachContractRenderer(w, why)) {
                slot = nullptr;
                engInternalDestroyWorld(w);
                return fail(ENG_ERROR_UNSUPPORTED, "the renderer behind the contract could not start: " + why);
            }
        }
        // The modules' on_world_start, in order. One failing: the program's
        // hold is gone again and the slot free, as if the call had not happened.
        if (EngResult r = engInternalStartModules(engine, w); r != ENG_OK) {
            slot = nullptr;
            engInternalDestroyWorld(w);
            return r;
        }
        *out = w;
        return ENG_OK;
    });
}

EngResult engDestroyWorld(EngWorld* w) {
    return guard<EngResult>(ENG_ERROR_INTERNAL, [&]() -> EngResult {
        if (!w) return ENG_OK;
        if (EngResult r = checkWorld(w); r != ENG_OK) return r;
        if (!w->open.empty()) {
            return fail(ENG_ERROR_REFUSED, "engDestroyWorld refused: a query iteration is open (engQueryEnd it first)");
        }
        if (w->running) {
            return fail(ENG_ERROR_REFUSED, "engDestroyWorld refused: called from inside a system");
        }
        if (!w->engine) {
            return fail(ENG_ERROR_REFUSED, "engDestroyWorld refused: this world is the project's simulation, "
                                "and only its program's engCreateWorld handle can be destroyed");
        }
        if (engInternalInModuleCall(w->engine)) {
            return fail(ENG_ERROR_REFUSED, "engDestroyWorld refused: called from a module's callback");
        }
        if (EngResult r = engInternalFrameIsYours(w->engine, "engDestroyWorld"); r != ENG_OK) return r;
        // The modules stop first, in reverse, while the world still works.
        engInternalStopModules(w->engine, w);
        // The renderer reading it goes while it still works, and waits for
        // the next world (BUG-0298).
        if (EngineRuntime* rt = engInternalRuntime(w->engine)) rt->detachContractRenderer();
        engInternalWorldSlot(w->engine) = nullptr;
        engInternalDestroyWorld(w);
        return ENG_OK;
    });
}

EngResult engGetWorldEngine(EngWorld* w, EngEngine** out) {
    return guard<EngResult>(ENG_ERROR_INTERNAL, [&]() -> EngResult {
        if (out) *out = nullptr;
        if (EngResult r = checkWorld(w); r != ENG_OK) return r;
        if (!out) return fail(ENG_ERROR_INVALID_ARGUMENT, "out is NULL");
        EngEngine* e = w->engine ? w->engine : w->host;
        if (!e) return fail(ENG_ERROR_NOT_FOUND, "this world has no engine handle");
        *out = e;
        return ENG_OK;
    });
}

// ── Entities ─────────────────────────────────────────────────────────────────
EngResult engCreateEntity(EngWorld* w, const char* name, EngEntity* out) {
    return guard<EngResult>(ENG_ERROR_INTERNAL, [&]() -> EngResult {
        if (EngResult r = checkWorld(w); r != ENG_OK) return r;
        if (!out) return fail(ENG_ERROR_INVALID_ARGUMENT, "out is NULL");
        if (EngResult r = engInternalCheckText(name, "name"); r != ENG_OK) return r;
        flecs::entity e = w->w->entity();
        if (name) e.set<Name>({name});
        // In a world that simulates, game code makes it, and makes it again
        // at the next Play: never saved (made.h). In the editor's world an
        // editor tool places it: authored, saved.
        if (makesMade(*w->w)) e.add<Made>();
        // Made while the world simulates: its stable id now, from the
        // simulation's sequence (the same on every replay). A command names
        // its target by that id, so a character a game spawns (its player, an
        // enemy) is steered through the command stream and composes; with
        // none, engCharMove moved it directly. Outside a simulation an entity
        // gets its id when something asks (engGetEntityStableId, a save).
        if (w->w->has<StableIdSequence>()) e.set<EntityId>({mintEntityId(*w->w)});
        *out = e.id();
        return ENG_OK;
    });
}

EngResult engDestroyEntity(EngWorld* w, EngEntity e) {
    return guard<EngResult>(ENG_ERROR_INTERNAL, [&]() -> EngResult {
        if (EngResult r = checkOwnEntity(w, e); r != ENG_OK) return r;
        ecs_delete(raw(w), e);
        return ENG_OK;
    });
}

EngBool engIsEntityAlive(EngWorld* w, EngEntity e) {
    return guard<EngBool>(ENG_FALSE, [&]() -> EngBool {
        return checkWorld(w) == ENG_OK && e && ecs_is_valid(raw(w), e) && ecs_is_alive(raw(w), e) ? ENG_TRUE : ENG_FALSE;
    });
}

EngResult engCloneEntity(EngWorld* w, EngEntity src, const char* name, EngEntity* out) {
    return guard<EngResult>(ENG_ERROR_INTERNAL, [&]() -> EngResult {
        if (out) *out = 0;
        if (EngResult r = checkOwnEntity(w, src); r != ENG_OK) return r;
        if (!out) return fail(ENG_ERROR_INVALID_ARGUMENT, "out is NULL");
        if (EngResult r = engInternalCheckText(name, "name"); r != ENG_OK) return r;
        // Inside a query's iteration changes are deferred, and the copy could
        // not be read back; a system with no query runs undeferred.
        if (!w->open.empty())
            return fail(ENG_ERROR_REFUSED, "not between engQueryBegin and engQueryEnd (a system with no query may clone)");
        flecs::world& fw = *w->w;
        // The ids first: setting the copy's components never moves the source.
        const ecs_type_t* type = ecs_get_type(fw.c_ptr(), src);
        std::vector<ecs_id_t> ids(type ? type->array : nullptr, type ? type->array + type->count : nullptr);
        const ecs_id_t skipId = fw.id<EntityId>(), skipPrev = fw.id<PrevTransform>();
        flecs::entity copy = fw.entity();
        for (ecs_id_t id : ids) {
            // Not copied: the stable id (its own, below), the interpolation
            // history (the runtime starts one from the placed pose), the flecs
            // name (unique among siblings), and prefab links.
            if (id == skipId || id == skipPrev) continue;
            if (ECS_IS_PAIR(id) && (ECS_PAIR_FIRST(id) == ecs_id(EcsIdentifier) || ECS_PAIR_FIRST(id) == EcsIsA)) continue;
            if (id == EcsPrefab) continue;
            const ecs_type_info_t* ti = ecs_get_type_info(fw.c_ptr(), id);
            if (ti && ti->size) ecs_set_id(fw.c_ptr(), copy, id, (size_t)ti->size, ecs_get_id(fw.c_ptr(), src, id));
            else ecs_add_id(fw.c_ptr(), copy, id);
        }
        ensureEntityId(copy);
        if (makesMade(fw)) copy.add<Made>();     // game code's copy: never saved (made.h)
        else copy.remove<Made>();                // an editor tool's: authored, whatever it copied
        if (name) copy.set<Name>({name});
        *out = copy.id();
        return ENG_OK;
    });
}

EngEntity engFindEntity(EngWorld* w, const char* name) {
    return guard<EngEntity>(0, [&]() -> EngEntity {
        if (checkWorld(w) != ENG_OK || !name || engInternalCheckText(name, "name") != ENG_OK) return 0;
        EngEntity found = 0;
        w->w->each([&](flecs::entity e, const Name& n) {
            if (!found && n.value == name) found = e.id();
        });
        return found;
    });
}

EngResult engGetEntityName(EngWorld* w, EngEntity e, char* buffer, uint32_t capacity, uint32_t* outLength) {
    return guard<EngResult>(ENG_ERROR_INTERNAL, [&]() -> EngResult {
        if (EngResult r = checkEntity(w, e); r != ENG_OK) return r;
        if (!outLength) return fail(ENG_ERROR_INVALID_ARGUMENT, "out_length is NULL");
        if (capacity && !buffer) return fail(ENG_ERROR_INVALID_ARGUMENT, "capacity is not zero but buffer is NULL");
        const Name* n = flecs::entity(*w->w, e).try_get<Name>();
        const std::string& v = n ? n->value : std::string();
        if (v.size() > UINT32_MAX - 1) return fail(ENG_ERROR_INTERNAL, "the name is too long for a uint32_t length");
        *outLength = (uint32_t)v.size();
        if (capacity) {
            const size_t k = std::min<size_t>(v.size(), capacity - 1);
            std::memcpy(buffer, v.data(), k);
            buffer[k] = '\0';
        }
        return ENG_OK;
    });
}

EngResult engSetEntityName(EngWorld* w, EngEntity e, const char* name) {
    return guard<EngResult>(ENG_ERROR_INTERNAL, [&]() -> EngResult {
        if (EngResult r = checkOwnEntity(w, e); r != ENG_OK) return r;
        if (EngResult r = engInternalCheckText(name, "name"); r != ENG_OK) return r;
        flecs::entity en(*w->w, e);
        if (!name || !*name) en.remove<Name>();
        else en.set<Name>({name});
        return ENG_OK;
    });
}

// The parents queued in this deferred scope: the running Play's script
// host keeps those of its scripts' callbacks (BUG-0167); anyone else's are the
// world's own. Without them a cycle or an over-deep chain made of queued
// parents reached flecs, which aborts (BUG-0236).
static PendingParents* pendingOf(EngWorld* w) {
    if (w->rt)
        if (ScriptHost* h = w->rt->ctx().scriptHost; h && h->world() == w->w) return h->pendingParents();
    if (!w->w->is_deferred()) w->pendingParents.clear();
    return &w->pendingParents;
}

EngResult engSetEntityParent(EngWorld* w, EngEntity child, EngEntity parent) {
    return guard<EngResult>(ENG_ERROR_INTERNAL, [&]() -> EngResult {
        if (EngResult r = checkOwnEntity(w, child); r != ENG_OK) return r;
        flecs::entity c(*w->w, child);
        PendingParents* pending = pendingOf(w);
        if (!parent) {
            c.remove(flecs::ChildOf, flecs::Wildcard);
            if (w->w->is_deferred()) pending->set(child, 0);
            return ENG_OK;
        }
        if (EngResult r = checkOwnEntity(w, parent); r != ENG_OK) return r;
        if (!safeReparent(c, flecs::entity(*w->w, parent), pending))
            return fail(ENG_ERROR_REFUSED, "parenting " + std::to_string(child) + " to " + std::to_string(parent) +
                                           " was refused: it would make a cycle, or a chain too deep");
        return ENG_OK;
    });
}

EngEntity engGetEntityParent(EngWorld* w, EngEntity child) {
    return guard<EngEntity>(0, [&]() -> EngEntity {
        if (checkEntity(w, child) != ENG_OK) return 0;
        return flecs::entity(*w->w, child).target(flecs::ChildOf).id();
    });
}

EngResult engGetEntityParents(EngWorld* w, const EngEntity* children, uint32_t count, EngEntity* out) {
    return guard<EngResult>(ENG_ERROR_INTERNAL, [&]() -> EngResult {
        if (EngResult r = checkWorld(w); r != ENG_OK) return r;
        if (count && (!children || !out))
            return fail(ENG_ERROR_INVALID_ARGUMENT, "count is not zero but children or out_parents is NULL");
        flecs::world_t* fw = raw(w);
        for (uint32_t i = 0; i < count; ++i) {
            const EngEntity e = children[i];
            out[i] = e && ecs_is_valid(fw, e) && ecs_is_alive(fw, e) ? ecs_get_target(fw, e, EcsChildOf, 0) : 0;
        }
        return ENG_OK;
    });
}

EngResult engGetEntityStableId(EngWorld* w, EngEntity e, uint64_t out[2]) {
    return guard<EngResult>(ENG_ERROR_INTERNAL, [&]() -> EngResult {
        if (EngResult r = checkOwnEntity(w, e); r != ENG_OK) return r;
        if (!out) return fail(ENG_ERROR_INVALID_ARGUMENT, "out is NULL");
        out[0] = ensureEntityId(flecs::entity(*w->w, e));
        out[1] = 0;
        return ENG_OK;
    });
}

EngEntity engFindEntityByStableId(EngWorld* w, const uint64_t id[2]) {
    return guard<EngEntity>(0, [&]() -> EngEntity {
        if (checkWorld(w) != ENG_OK || !id || !id[0] || id[1]) return 0;
        return findById(*w->w, id[0]).id();
    });
}

// ── Components ───────────────────────────────────────────────────────────────
// engRegisterComponent on a flecs world: the C API's world, or one with no
// EngWorld (the edited world a project kit's declared components go into,
// eng_module.h). *index: the component's row in the world's table.
static EngResult registerIn(flecs::world& fw, const EngComponentDesc* in, size_t* index) {
    CapiComponents* table = tableOf(fw);
    const Undeferred undeferred(fw.c_ptr());
    if (!in || in->struct_size < sizeof(uint32_t)) return fail(ENG_ERROR_INVALID_ARGUMENT, "desc is NULL or has no struct_size (start it with ENG_INIT)");
    EngComponentDesc d{};
    std::memcpy(&d, in, std::min<size_t>(in->struct_size, sizeof d));
    if (!d.name || !*d.name) return fail(ENG_ERROR_INVALID_ARGUMENT, "the component has no name");
    if (EngResult r = engInternalCheckText(d.name, "the component's name"); r != ENG_OK) return r;
    const std::string name = d.name;
    if (name.find('.') == std::string::npos || name.front() == '.' || name.back() == '.')
        return fail(ENG_ERROR_INVALID_ARGUMENT, "'" + name + "' is not namespaced (\"kit.Name\")");
    if (name.rfind("core.", 0) == 0)
        return fail(ENG_ERROR_REFUSED, "'" + name + "' is the engine's namespace: use engFindComponent");
    if (d.flags & ~uint32_t(ENG_COMPONENT_TRANSIENT | ENG_COMPONENT_EDITOR_ADDABLE))
        return fail(ENG_ERROR_INVALID_ARGUMENT, name + ": flags has bits this version does not know (" +
                                                std::to_string(d.flags) + ")");
    if ((d.flags & ENG_COMPONENT_TRANSIENT) && (d.flags & ENG_COMPONENT_EDITOR_ADDABLE))
        return fail(ENG_ERROR_INVALID_ARGUMENT, name + ": ENG_COMPONENT_EDITOR_ADDABLE with ENG_COMPONENT_TRANSIENT "
                                                "(a component never saved cannot be authored)");
    if (d.migrate) return fail(ENG_ERROR_UNSUPPORTED, name + ": migrate is not in this version");
    if (!d.size) return fail(ENG_ERROR_INVALID_ARGUMENT, name + ": size is 0 (a tag is not a component here)");
    if (d.size > kMaxComponentBytes)   // BUG-0116: flecs sizes are int32; 2 GiB aborted it
        return fail(ENG_ERROR_INVALID_ARGUMENT, name + ": size " + std::to_string(d.size) +
                                                " is over the limit of 16 MiB a component");
    if (!d.align || (d.align & (d.align - 1)) || d.align > 64 || d.size % d.align)
        return fail(ENG_ERROR_INVALID_ARGUMENT, name + ": align " + std::to_string(d.align) +
                                                " is not a power of two up to 64 that divides size " + std::to_string(d.size));
    std::vector<EntitySerde::DynamicField> fields;
    if (EngResult r = checkFields(d, fields); r != ENG_OK) return r;
    std::vector<uint8_t> defaults(d.size, 0);
    if (d.defaults) std::memcpy(defaults.data(), d.defaults, d.size);
    std::vector<uint32_t> blobOffsets, textFields;
    for (uint32_t i = 0; i < fields.size(); ++i)
        if (fields[i].type == ENG_FIELD_FIXED_STRING) textFields.push_back(i);
    for (const auto& f : fields) {
        if (f.type != ENG_FIELD_BLOB) continue;
        uint64_t h; std::memcpy(&h, defaults.data() + f.offset, 8);
        if (h) return fail(ENG_ERROR_INVALID_ARGUMENT, name + ": the default of BLOB field '" + f.name +
                                                       "' must be 0 (a default cannot hold bytes)");
        blobOffsets.push_back(f.offset);
    }

    for (size_t i = 0; i < table->comps.size(); ++i) {
        const CompEntry& c = table->comps[i];
        if (c.name != name) continue;
        std::string why;
        if (!sameSchema(c, d, fields, defaults, why))
            return fail(ENG_ERROR_REFUSED, "'" + name + "' is already registered differently: " + why);
        table->comps[i].flags |= d.flags & ENG_COMPONENT_EDITOR_ADDABLE;
        *index = i;
        return ENG_OK;
    }
    if (const auto* s = EntitySerde::schemas().byName(name); s && s->key != name)
        return fail(ENG_ERROR_REFUSED, "'" + name + "' is already a scene schema of the engine's");

    CompEntry c;
    c.name = name;
    c.size = d.size;
    c.align = d.align;
    c.revision = d.revision;
    c.flags = d.flags;
    c.fields = fields;
    c.defaults = defaults;
    c.blobOffsets = blobOffsets;
    c.textFields = textFields;
    if (EngResult r = checkTextFields(c, defaults.data(), c.size); r != ENG_OK) return r;   // the defaults too
    std::string why;
    if (!installComponent(fw, std::move(c), why)) return fail(ENG_ERROR_REFUSED, "'" + name + "' " + why);
    *index = table->comps.size() - 1;
    return ENG_OK;
}

EngResult engRegisterComponent(EngWorld* w, const EngComponentDesc* in, EngComponent* out) {
    return guard<EngResult>(ENG_ERROR_INTERNAL, [&]() -> EngResult {
        if (EngResult r = checkWorld(w); r != ENG_OK) return r;
        if (!out) return fail(ENG_ERROR_INVALID_ARGUMENT, "out is NULL");
        *out = 0;
        size_t i = 0;
        if (EngResult r = registerIn(*w->w, in, &i); r != ENG_OK) return r;
        *out = compHandle(w, i);
        return ENG_OK;
    });
}

} // extern "C": an engine-internal call, C++ (eng_internal.h)

EngResult engInternalRegisterDeclared(flecs::world& fw, const EngModuleDesc& m) {
    return guard<EngResult>(ENG_ERROR_INTERNAL, [&]() -> EngResult {
        for (uint32_t k = 0; k < m.component_count; ++k) {
            size_t i = 0;
            if (EngResult r = registerIn(fw, m.components[k], &i); r != ENG_OK) {
                const std::string why = engGetLastErrorMessage();
                return fail(r, "module '" + std::string(m.name) + "': declared component " + std::to_string(k) + ": " + why);
            }
        }
        return ENG_OK;
    });
}

extern "C" {

EngComponent engFindComponent(EngWorld* w, const char* name) {
    return guard<EngComponent>(0, [&]() -> EngComponent {
        if (checkWorld(w) != ENG_OK) return 0;
        if (!name) { engInternalSetError("name is NULL"); return 0; }
        if (engInternalCheckText(name, "name") != ENG_OK) return 0;
        for (size_t i = 0; i < w->table->comps.size(); ++i)
            if (w->table->comps[i].name == name) return compHandle(w, i);
        engInternalSetError(std::string("no component '") + name + "' in this world" +
                            (std::string(name).rfind("core.", 0) == 0
                                 ? " (this version exposes core.Transform, core.Camera, "
                                   "core.CharacterController, core.CharacterState, core.Light, core.MeshRenderer, "
                                   "core.RigidBody and core.CollisionEvents as bytes; "
                                   "an entity's name is engGetEntityName)" : ""));
        return 0;
    });
}

// ── One entity at a time ─────────────────────────────────────────────────────
EngResult engGetComponentSize(EngWorld* w, EngComponent c, uint32_t* out) {
    return guard<EngResult>(ENG_ERROR_INTERNAL, [&]() -> EngResult {
        if (out) *out = 0;
        const CompEntry* ce;
        if (EngResult r = checkWorld(w); r != ENG_OK) return r;
        if (EngResult r = checkComp(w, c, &ce); r != ENG_OK) return r;
        if (!out) return fail(ENG_ERROR_INVALID_ARGUMENT, "out is NULL");
        *out = ce->size;
        return ENG_OK;
    });
}

EngResult engCheckComponentSize(EngWorld* w, EngComponent c, uint32_t size) {
    return guard<EngResult>(ENG_ERROR_INTERNAL, [&]() -> EngResult {
        const CompEntry* ce;
        if (EngResult r = checkWorld(w); r != ENG_OK) return r;
        if (EngResult r = checkComp(w, c, &ce); r != ENG_OK) return r;
        return checkSize(*ce, size);
    });
}

// Refused when only the engine writes it (WO-113).
EngResult checkWritable(const CompEntry& ce, const char* what) {
    if (!ce.writtenBy) return ENG_OK;
    return fail(ENG_ERROR_REFUSED, std::string(what) + ": " + ce.name + " is written by " + ce.writtenBy +
                                   "; read it, do not write it");
}

EngResult engAddComponent(EngWorld* w, EngEntity e, EngComponent c, const void* initial, uint32_t size) {
    return guard<EngResult>(ENG_ERROR_INTERNAL, [&]() -> EngResult {
        if (EngResult r = checkOwnEntity(w, e); r != ENG_OK) return r;
        const CompEntry* ce;
        if (EngResult r = checkComp(w, c, &ce); r != ENG_OK) return r;
        if (EngResult r = checkWritable(*ce, "engAddComponent"); r != ENG_OK) return r;
        if (initial)
            if (EngResult r = checkSize(*ce, size); r != ENG_OK) return r;
        if (ecs_has_id(raw(w), e, ce->id)) return fail(ENG_ERROR_REFUSED, "entity already has " + ce->name);
        std::vector<uint8_t> in = ce->defaults;
        if (initial) std::memcpy(in.data(), initial, size);   // an older kit's are the first of them
        if (EngResult r = admit(*ce, in.data()); r != ENG_OK) return r;
        if (EngResult r = checkTextFields(*ce, in.data(), ce->size); r != ENG_OK) return r;
        ecs_set_id(raw(w), e, ce->id, ce->size, in.data());
        return ENG_OK;
    });
}

EngResult engRemoveComponent(EngWorld* w, EngEntity e, EngComponent c) {
    return guard<EngResult>(ENG_ERROR_INTERNAL, [&]() -> EngResult {
        if (EngResult r = checkOwnEntity(w, e); r != ENG_OK) return r;
        const CompEntry* ce;
        if (EngResult r = checkComp(w, c, &ce); r != ENG_OK) return r;
        if (EngResult r = checkWritable(*ce, "engRemoveComponent"); r != ENG_OK) return r;
        ecs_remove_id(raw(w), e, ce->id);
        return ENG_OK;
    });
}

EngBool engHasComponent(EngWorld* w, EngEntity e, EngComponent c) {
    return guard<EngBool>(ENG_FALSE, [&]() -> EngBool {
        const CompEntry* ce;
        if (checkEntity(w, e) != ENG_OK || checkComp(w, c, &ce) != ENG_OK) return ENG_FALSE;
        return ecs_has_id(raw(w), e, ce->id) ? ENG_TRUE : ENG_FALSE;
    });
}

EngResult engGetComponent(EngWorld* w, EngEntity e, EngComponent c, void* out, uint32_t size) {
    return guard<EngResult>(ENG_ERROR_INTERNAL, [&]() -> EngResult {
        if (EngResult r = checkEntity(w, e); r != ENG_OK) return r;
        const CompEntry* ce;
        if (EngResult r = checkComp(w, c, &ce); r != ENG_OK) return r;
        if (EngResult r = checkSize(*ce, size); r != ENG_OK) return r;
        if (!out) return fail(ENG_ERROR_INVALID_ARGUMENT, "out is NULL");
        const void* p = ecs_get_id(raw(w), e, ce->id);
        if (!p) return fail(ENG_ERROR_NOT_FOUND, "entity has no " + ce->name);
        std::memcpy(out, p, size);
        return ENG_OK;
    });
}

EngResult engGetComponents(EngWorld* w, const EngEntity* es, uint32_t count, EngComponent c, void* out,
                           uint32_t size, EngBool* found) {
    return guard<EngResult>(ENG_ERROR_INTERNAL, [&]() -> EngResult {
        if (EngResult r = checkWorld(w); r != ENG_OK) return r;
        const CompEntry* ce;
        if (EngResult r = checkComp(w, c, &ce); r != ENG_OK) return r;
        if (EngResult r = checkSize(*ce, size); r != ENG_OK) return r;
        if (count && (!es || !out)) return fail(ENG_ERROR_INVALID_ARGUMENT, "count is not zero but entities or out is NULL");
        // The checks once, then one lookup an entity: what a renderer reading
        // a frame's changes pays for each (WO-099).
        flecs::world_t* fw = raw(w);
        auto* dst = static_cast<uint8_t*>(out);
        for (uint32_t i = 0; i < count; ++i, dst += size) {
            const EngEntity e = es[i];
            const void* p = e && ecs_is_valid(fw, e) && ecs_is_alive(fw, e) ? ecs_get_id(fw, e, ce->id) : nullptr;
            if (p) std::memcpy(dst, p, size);
            else std::memset(dst, 0, size);
            if (found) found[i] = p ? ENG_TRUE : ENG_FALSE;
        }
        return ENG_OK;
    });
}

EngResult engSetComponent(EngWorld* w, EngEntity e, EngComponent c, const void* bytes, uint32_t size) {
    return guard<EngResult>(ENG_ERROR_INTERNAL, [&]() -> EngResult {
        if (EngResult r = checkEntity(w, e); r != ENG_OK) return r;
        const CompEntry* ce;
        if (EngResult r = checkComp(w, c, &ce); r != ENG_OK) return r;
        if (EngResult r = checkWritable(*ce, "engSetComponent"); r != ENG_OK) return r;
        if (EngResult r = checkSize(*ce, size); r != ENG_OK) return r;
        // One of the engine's own never has a component of the table's, so an
        // entity that has this one needs no second look (it costs 40 ns).
        if (!ecs_has_id(raw(w), e, ce->id))
            if (EngResult r = checkOwnEntity(w, e); r != ENG_OK) return r;
        if (!bytes) return fail(ENG_ERROR_INVALID_ARGUMENT, "bytes is NULL");
        if (EngResult r = checkTextFields(*ce, static_cast<const uint8_t*>(bytes), size); r != ENG_OK) return r;
        if (ce->admit || size != ce->size) {
            std::vector<uint8_t> in = ce->defaults;
            if (size != ce->size)   // an older kit: what it does not know stays as it is
                if (const void* now = ecs_get_id(raw(w), e, ce->id)) std::memcpy(in.data(), now, ce->size);
            std::memcpy(in.data(), bytes, size);
            if (EngResult r = admit(*ce, in.data()); r != ENG_OK) return r;
            ecs_set_id(raw(w), e, ce->id, ce->size, in.data());   // OnSet: the change stream sees it
            return ENG_OK;
        }
        ecs_set_id(raw(w), e, ce->id, size, bytes);   // OnSet: the change stream sees it
        return ENG_OK;
    });
}

// ── Queries ──────────────────────────────────────────────────────────────────
EngResult engCreateQuery(EngWorld* w, const EngQueryDesc* in, EngQuery* out) {
    return guard<EngResult>(ENG_ERROR_INTERNAL, [&]() -> EngResult {
        if (EngResult r = checkWorld(w); r != ENG_OK) return r;
        if (!out) return fail(ENG_ERROR_INVALID_ARGUMENT, "out is NULL");
        *out = 0;
        if (!in || in->struct_size < sizeof(uint32_t)) return fail(ENG_ERROR_INVALID_ARGUMENT, "desc is NULL or has no struct_size (start it with ENG_INIT)");
        EngQueryDesc d{};
        std::memcpy(&d, in, std::min<size_t>(in->struct_size, sizeof d));
        if (!d.term_count || d.term_count > kMaxTerms)
            return fail(ENG_ERROR_INVALID_ARGUMENT, "term_count must be 1 to " + std::to_string(kMaxTerms) +
                                                    "; it was " + std::to_string(d.term_count));
        if (!d.terms) return fail(ENG_ERROR_INVALID_ARGUMENT, "terms is NULL");
        QueryEntry qe;
        ecs_query_desc_t qd{};
        bool anyColumnOrWith = false;
        for (uint32_t i = 0; i < d.term_count; ++i) {
            const EngQueryTerm& t = d.terms[i];
            const CompEntry* ce;
            if (EngResult r = checkComp(w, t.component, &ce); r != ENG_OK) return r;
            if (t.reserved) return fail(ENG_ERROR_INVALID_ARGUMENT, "term " + std::to_string(i) + ": reserved must be zero");
            if (t.access > ENG_ACCESS_WRITE_MARKED) return fail(ENG_ERROR_INVALID_ARGUMENT, "term " + std::to_string(i) + ": unknown access " + std::to_string(t.access));
            if (t.access == ENG_ACCESS_WRITE || t.access == ENG_ACCESS_WRITE_MARKED)
                if (EngResult r = checkWritable(*ce, ("engCreateQuery: term " + std::to_string(i)).c_str()); r != ENG_OK) return r;
            const bool column = t.access != ENG_ACCESS_WITH && t.access != ENG_ACCESS_WITHOUT;
            if (column && !t.size)
                return fail(ENG_ERROR_INVALID_ARGUMENT, "term " + std::to_string(i) + " (" + ce->name + "): size is 0; set it to sizeof your struct (ENG_TERM)");
            if (t.size)
                if (EngResult r = checkSize(*ce, t.size); r != ENG_OK) return r;
            ecs_term_t& term = qd.terms[i];
            term.id = ce->id;
            term.src.id = EcsSelf;   // rows of this entity: never inherited, so every column is an array
            switch (t.access) {
                case ENG_ACCESS_READ:    term.inout = EcsIn; break;
                case ENG_ACCESS_WRITE:
                case ENG_ACCESS_WRITE_MARKED: term.inout = EcsInOut; break;
                case ENG_ACCESS_WITH:    term.inout = EcsInOutNone; break;
                case ENG_ACCESS_WITHOUT: term.inout = EcsInOutNone; term.oper = EcsNot; break;
            }
            if (t.access != ENG_ACCESS_WITHOUT) anyColumnOrWith = true;
            qe.access.push_back(t.access);
            qe.ids.push_back(ce->id);
            qe.sizes.push_back(ce->size);
            qe.asked.push_back(column ? t.size : ce->size);
            const bool writes = t.access == ENG_ACCESS_WRITE || t.access == ENG_ACCESS_WRITE_MARKED;
            qe.blobTerms.push_back(writes && !ce->blobOffsets.empty() ? ce : nullptr);
        }
        if (!anyColumnOrWith) return fail(ENG_ERROR_INVALID_ARGUMENT, "a query of WITHOUT terms only would match every entity");
        qd.cache_kind = EcsQueryCacheAuto;
        qe.q = ecs_query_init(raw(w), &qd);
        if (!qe.q) return fail(ENG_ERROR_INTERNAL, "the query could not be built");
        // The C kit whose code runs now owns it, so it goes at the kit's stop
        // (engInternalDropOwned), in a reused slot as in a new one. It was set
        // only on the new-slot path, so a kit's second Play left its queries
        // behind (review, 2026-11-28; eng_world_scene_test).
        qe.owner = w->owner;
        // Reuse a free slot, with its generation bumped, so a stale handle is
        // refused. A slot at the last generation is retired, as a system's is:
        // wrapping to 1 gave a handle destroyed 65 535 uses ago the new query
        // (BUG-0161).
        for (size_t i = 0; i < w->queries.size(); ++i) {
            if (w->queries[i].q || w->queries[i].gen == 0xFFFF) continue;
            qe.gen = (uint16_t)(w->queries[i].gen + 1);
            w->queries[i] = std::move(qe);
            *out = (((EngQuery)w->queries[i].gen << 16) | (EngQuery)(i + 1)) ^ w->mark;
            return ENG_OK;
        }
        if (w->queries.size() >= 0xFFFF) { ecs_query_fini(qe.q); return fail(ENG_ERROR_OUT_OF_MEMORY, "65 535 queries are held"); }
        qe.gen = 1;
        w->queries.push_back(std::move(qe));
        *out = (((EngQuery)1 << 16) | (EngQuery)w->queries.size()) ^ w->mark;
        return ENG_OK;
    });
}

EngResult engDestroyQuery(EngWorld* w, EngQuery q) {
    return guard<EngResult>(ENG_ERROR_INTERNAL, [&]() -> EngResult {
        if (EngResult r = checkWorld(w); r != ENG_OK) return r;
        QueryEntry* qe = queryOf(w, q);
        if (!qe) return fail(ENG_ERROR_STALE_HANDLE, "engDestroyQuery: not a live query of this world");
        for (uint32_t u : qe->users)
            if (w->systems[u].live)
                return fail(ENG_ERROR_REFUSED, "engDestroyQuery refused: system '" + w->systems[u].name +
                                               "' runs it (engDestroySystem it first)");
        for (const Iter& it : t_iters)
            if (it.token && it.world == w && it.query == (q & 0xFFFFu) && !it.system)
                return fail(ENG_ERROR_REFUSED, "engDestroyQuery refused: the query has an open iteration");
        // What is left open belongs to a system that has just ended itself, and
        // whose function is still running: the query goes when that returns.
        if (qe->open) { qe->ending = true; return ENG_OK; }
        ecs_query_fini(qe->q);
        qe->q = nullptr;
        return ENG_OK;
    });
}

EngResult engQueryBegin(EngWorld* w, EngQuery q, EngQueryIter** out) {
    return guard<EngResult>(ENG_ERROR_INTERNAL, [&]() -> EngResult {
        if (EngResult r = checkWorld(w); r != ENG_OK) return r;
        if (!out) return fail(ENG_ERROR_INVALID_ARGUMENT, "out is NULL");
        *out = nullptr;
        QueryEntry* qe = queryOf(w, q);
        if (!qe) return fail(ENG_ERROR_STALE_HANDLE, "not a live query of this world");
        Iter* it = beginIter(w, *qe, q & 0xFFFFu, false);
        if (!it) return fail(ENG_ERROR_OUT_OF_MEMORY, "too many iterations are open");
        *out = it->token;
        return ENG_OK;
    });
}

EngBool engQueryNext(EngQueryIter* iter, EngQueryBatch* out) {
    return guard<EngBool>(ENG_FALSE, [&]() -> EngBool {
        if (!out) { engInternalSetError("out is NULL"); return ENG_FALSE; }
        if (out->struct_size < sizeof(uint32_t)) { engInternalSetError("the batch's struct_size is not set (start it with ENG_INIT)"); return ENG_FALSE; }
        Iter* it = checkIter(iter, "engQueryNext");
        if (!it) return ENG_FALSE;
        if (it->system) { engInternalSetError("engQueryNext refused: the engine moves a system's own iteration"); return ENG_FALSE; }
        return nextBatch(it, out) ? ENG_TRUE : ENG_FALSE;
    });
}

EngResult engQueryEnd(EngQueryIter* iter) {
    return guard<EngResult>(ENG_ERROR_INTERNAL, [&]() -> EngResult {
        Iter* it = checkIter(iter, "engQueryEnd");
        if (!it) return iter ? ENG_ERROR_STALE_HANDLE : ENG_ERROR_INVALID_ARGUMENT;
        if (it->system) return fail(ENG_ERROR_REFUSED, "engQueryEnd refused: the engine ends a system's own iteration");
        endIter(it);
        return ENG_OK;
    });
}

EngResult engMarkChanged(EngQueryIter* iter, uint32_t term, uint32_t first, uint32_t count) {
    return guard<EngResult>(ENG_ERROR_INTERNAL, [&]() -> EngResult {
        Iter* it = checkIter(iter, "engMarkChanged");
        if (!it) return iter ? ENG_ERROR_STALE_HANDLE : ENG_ERROR_INVALID_ARGUMENT;
        if (!it->batch) return fail(ENG_ERROR_REFUSED, "engMarkChanged: no current batch");
        EngWorld* w = it->world;
        QueryEntry& qe = w->queries[it->query - 1];
        if (term >= qe.ids.size() || qe.access[term] != ENG_ACCESS_WRITE_MARKED)
            return fail(ENG_ERROR_INVALID_ARGUMENT, "engMarkChanged: term " + std::to_string(term) + " is not ENG_ACCESS_WRITE_MARKED");
        const uint32_t n = (uint32_t)it->it.count;
        if (first > n || count > n - first)
            return fail(ENG_ERROR_INVALID_ARGUMENT, "engMarkChanged: rows [" + std::to_string(first) + ", " + std::to_string((uint64_t)first + count) +
                                                    ") are outside the batch of " + std::to_string(n));
        markRows(w, qe.ids[term], it->it.entities + first, count);
        return ENG_OK;
    });
}

// ── Blobs ────────────────────────────────────────────────────────────────────
EngResult engCreateBlob(EngWorld* w, const void* bytes, uint32_t size, EngBlob* out) {
    return guard<EngResult>(ENG_ERROR_INTERNAL, [&]() -> EngResult {
        if (EngResult r = checkWorld(w); r != ENG_OK) return r;
        if (!out) return fail(ENG_ERROR_INVALID_ARGUMENT, "out is NULL");
        *out = 0;
        if (size > kMaxBlobBytes)
            return fail(ENG_ERROR_INVALID_ARGUMENT, "a blob is at most 16 MiB in this version; size was " + std::to_string(size));
        *out = blobsOf(*w->w)->create(static_cast<const uint8_t*>(bytes), size);
        return ENG_OK;
    });
}

EngResult engGetBlob(EngWorld* w, EngBlob blob, const void** outBytes, uint32_t* outSize) {
    return guard<EngResult>(ENG_ERROR_INTERNAL, [&]() -> EngResult {
        if (EngResult r = checkWorld(w); r != ENG_OK) return r;
        if (!outBytes || !outSize) return fail(ENG_ERROR_INVALID_ARGUMENT, "out_bytes or out_size is NULL");
        *outBytes = nullptr;
        *outSize = 0;
        if (!blob) return fail(ENG_ERROR_INVALID_ARGUMENT, "blob is 0");
        const BlobStore* st = storeOf(w);
        const uint8_t* p = nullptr;
        uint32_t n = 0;
        if (!st || !st->bytes(blob, p, n)) return fail(ENG_ERROR_STALE_HANDLE, "blob " + std::to_string(blob) + " is not live");
        *outBytes = p;
        *outSize = n;
        return ENG_OK;
    });
}

EngResult engSetBlob(EngWorld* w, EngBlob blob, const void* bytes, uint32_t size) {
    return guard<EngResult>(ENG_ERROR_INTERNAL, [&]() -> EngResult {
        if (EngResult r = checkWorld(w); r != ENG_OK) return r;
        if (!blob) return fail(ENG_ERROR_INVALID_ARGUMENT, "blob is 0");
        if (size > kMaxBlobBytes)
            return fail(ENG_ERROR_INVALID_ARGUMENT, "a blob is at most 16 MiB in this version; size was " + std::to_string(size));
        BlobStore* st = storeOf(w);
        BlobStore::Slot* sl = st ? st->find(blob) : nullptr;
        if (!sl) return fail(ENG_ERROR_STALE_HANDLE, "blob " + std::to_string(blob) + " is not live");
        if (bytes) sl->bytes.assign(static_cast<const uint8_t*>(bytes), static_cast<const uint8_t*>(bytes) + size);
        else sl->bytes.assign(size, 0);
        // A change of the component that holds it.
        if (sl->held) { const EngEntity e = sl->entity; markRows(w, sl->component, &e, 1); }
        return ENG_OK;
    });
}

// ── Systems ──────────────────────────────────────────────────────────────────
EngResult engCreateSystem(EngWorld* w, const EngSystemDesc* in, EngSystem* out) {
    return guard<EngResult>(ENG_ERROR_INTERNAL, [&]() -> EngResult {
        if (EngResult r = checkWorld(w); r != ENG_OK) return r;
        if (!out) return fail(ENG_ERROR_INVALID_ARGUMENT, "out is NULL");
        *out = 0;
        if (!in || in->struct_size < sizeof(uint32_t)) return fail(ENG_ERROR_INVALID_ARGUMENT, "desc is NULL or has no struct_size (start it with ENG_INIT)");
        EngSystemDesc d{};
        std::memcpy(&d, in, std::min<size_t>(in->struct_size, sizeof d));
        if (!d.name || !*d.name) return fail(ENG_ERROR_INVALID_ARGUMENT, "the system has no name");
        if (EngResult r = engInternalCheckText(d.name, "the system's name"); r != ENG_OK) return r;
        const std::string name = d.name;
        if (name.find('.') == std::string::npos || name.front() == '.' || name.back() == '.')
            return fail(ENG_ERROR_INVALID_ARGUMENT, "'" + name + "' is not namespaced (\"kit.name\")");
        if (d.reserved) return fail(ENG_ERROR_INVALID_ARGUMENT, name + ": reserved must be zero");
        if (d.phase >= kPhases) return fail(ENG_ERROR_INVALID_ARGUMENT, name + ": unknown phase " + std::to_string(d.phase));
        if (!d.fn) return fail(ENG_ERROR_INVALID_ARGUMENT, name + ": fn is NULL");
        if (d.parallel) return fail(ENG_ERROR_UNSUPPORTED, name + ": parallel systems are not in this version");
        if (d.run_after_count && !d.run_after) return fail(ENG_ERROR_INVALID_ARGUMENT, name + ": run_after_count is not zero but run_after is NULL");
        QueryEntry* qe = nullptr;
        if (d.query && !(qe = queryOf(w, d.query)))
            return fail(ENG_ERROR_STALE_HANDLE, name + ": query " + std::to_string(d.query) + " is not a live query of this world");
        static const char* kPhaseName[kPhases] = {"FIXED_UPDATE", "UPDATE", "LATE_UPDATE", "POST_PHYSICS"};
        SystemEntry se;
        se.name = name;
        se.phase = d.phase;
        se.query = d.query;
        se.fn = d.fn;
        se.user = d.user;
        for (uint32_t i = 0; i < d.run_after_count; ++i) {
            if (!d.run_after[i] || !*d.run_after[i])
                return fail(ENG_ERROR_INVALID_ARGUMENT, name + ": run_after[" + std::to_string(i) + "] is empty");
            if (EngResult r = engInternalCheckText(d.run_after[i], (name + ": run_after[" + std::to_string(i) + "]").c_str());
                r != ENG_OK)
                return r;
            if (name == d.run_after[i]) return fail(ENG_ERROR_INVALID_ARGUMENT, name + ": runs after itself");
            se.after.emplace_back(d.run_after[i]);
        }
        bool edges = !se.after.empty();   // only run_after can make a cycle
        for (const SystemEntry& o : w->systems) {
            if (!o.live) continue;
            if (o.name == name) return fail(ENG_ERROR_REFUSED, "a system named '" + name + "' exists");
            if (o.phase == d.phase) {
                edges = edges || std::find(o.after.begin(), o.after.end(), name) != o.after.end();
                continue;
            }
            for (const std::string& a : se.after)
                if (a == o.name)
                    return fail(ENG_ERROR_REFUSED, name + " (" + kPhaseName[d.phase] + ") runs after " + a +
                                                   ", which is in " + kPhaseName[o.phase] + ": run_after names a system of the same phase");
            for (const std::string& a : o.after)
                if (a == name)
                    return fail(ENG_ERROR_REFUSED, o.name + " (" + kPhaseName[o.phase] + ") runs after " + name +
                                                   ", which would be in " + kPhaseName[d.phase] + ": run_after names a system of the same phase");
        }
        // A free slot, its generation bumped, or a new one.
        uint32_t idx = (uint32_t)w->systems.size();
        for (uint32_t i = 0; i < w->systems.size(); ++i)
            if (!w->systems[i].live && w->systems[i].gen != 0xFFFF && i != w->runningSystem) { idx = i; break; }
        if (idx == w->systems.size()) {
            if (idx >= 0xFFFF) return fail(ENG_ERROR_OUT_OF_MEMORY, "65 535 systems are held");
            w->systems.emplace_back();
        }
        se.gen = (uint16_t)(w->systems[idx].gen + 1);
        se.owner = w->owner;
        se.seq = w->nextSeq++;
        SystemEntry before = std::move(w->systems[idx]);
        w->systems[idx] = std::move(se);
        std::string cycle;
        if (edges && sortPhase(w, d.phase, idx, &cycle).empty() && !cycle.empty()) {
            const uint16_t gen = before.gen;
            w->systems[idx] = std::move(before);
            w->systems[idx].gen = gen;
            return fail(ENG_ERROR_REFUSED, name + ": run_after would make a cycle: " + cycle);
        }
        w->systems[idx].live = true;
        w->orderDirty[d.phase] = true;
        if (qe) qe->users.push_back(idx);
        *out = systemHandle(w, idx);
        return ENG_OK;
    });
}

EngResult engDestroySystem(EngWorld* w, EngSystem h) {
    return guard<EngResult>(ENG_ERROR_INTERNAL, [&]() -> EngResult {
        if (EngResult r = checkWorld(w); r != ENG_OK) return r;
        uint32_t idx = 0;
        SystemEntry* s = systemOf(w, h, &idx);
        if (!s) return fail(ENG_ERROR_STALE_HANDLE, "engDestroySystem: not a live system of this world");
        stopSystem(w, idx);
        return ENG_OK;
    });
}

// ── The change stream ────────────────────────────────────────────────────────
EngResult engSubscribeChanges(EngWorld* w, EngComponent c, EngChangeStream* out) {
    return guard<EngResult>(ENG_ERROR_INTERNAL, [&]() -> EngResult {
        if (EngResult r = checkWorld(w); r != ENG_OK) return r;
        if (!out) return fail(ENG_ERROR_INVALID_ARGUMENT, "out is NULL");
        *out = 0;
        const CompEntry* ce;
        if (EngResult r = checkComp(w, c, &ce); r != ENG_OK) return r;
        if (!w->open.empty()) return fail(ENG_ERROR_REFUSED, "not between engQueryBegin and engQueryEnd");
        // A Transform is relative to its parent, so a new parent is a change
        // of it (eng_world.h).
        const bool relative = ce->id == w->w->id<Transform>();
        const changes::StreamId id = changes::Streams::ensure(raw(w)).subscribe(ce->id, relative);
        w->streams.push_back(id);
        *out = id ^ w->mark;
        return ENG_OK;
    });
}

EngResult engUnsubscribeChanges(EngWorld* w, EngChangeStream s) {
    return guard<EngResult>(ENG_ERROR_INTERNAL, [&]() -> EngResult {
        if (EngResult r = checkWorld(w); r != ENG_OK) return r;
        s ^= w->mark;
        for (size_t i = 0; i < w->streams.size(); ++i) {
            if (w->streams[i] != s) continue;
            w->streams.erase(w->streams.begin() + (std::ptrdiff_t)i);
            if (changes::Streams* st = changes::Streams::of(raw(w))) st->unsubscribe(s);
            return ENG_OK;
        }
        return fail(ENG_ERROR_STALE_HANDLE, "engUnsubscribeChanges: not a stream of this world");
    });
}

EngResult engReadChanges(EngWorld* w, EngChangeStream s, EngChange* out, uint32_t* count) {
    return guard<EngResult>(ENG_ERROR_INTERNAL, [&]() -> EngResult {
        if (EngResult r = checkWorld(w); r != ENG_OK) return r;
        if (!count) return fail(ENG_ERROR_INVALID_ARGUMENT, "count is NULL");
        const uint32_t cap = *count;
        *count = 0;
        if (cap && !out) return fail(ENG_ERROR_INVALID_ARGUMENT, "out is NULL");
        s ^= w->mark;
        bool mine = false;
        for (changes::StreamId id : w->streams) mine = mine || id == s;
        if (!mine) return fail(ENG_ERROR_STALE_HANDLE, "not a live stream of this world");
        changes::Streams* st = changes::Streams::of(raw(w));
        std::vector<changes::Change> buf(cap);
        const uint32_t n = st ? st->read(s, buf.data(), cap) : 0;
        for (uint32_t i = 0; i < n; ++i) {
            out[i].entity = buf[i].entity;
            out[i].kind = (EngChangeKind)buf[i].kind;
            out[i].reserved = 0;
        }
        *count = n;
        return ENG_OK;
    });
}

} // extern "C"

// ── C components beyond the world that registered them (WO-096 part 2) ──────
namespace {
bool sameEntry(const CompEntry& a, const CompEntry& b) {
    if (a.size != b.size || a.align != b.align || a.revision != b.revision ||
        ((a.flags ^ b.flags) & ENG_COMPONENT_TRANSIENT) ||
        a.defaults != b.defaults || a.fields.size() != b.fields.size())
        return false;
    for (size_t i = 0; i < a.fields.size(); ++i)
        if (a.fields[i].name != b.fields[i].name || a.fields[i].type != b.fields[i].type ||
            a.fields[i].offset != b.fields[i].offset || a.fields[i].count != b.fields[i].count)
            return false;
    return true;
}
} // namespace

uint32_t engInternalMirrorComponents(flecs::world& from, flecs::world& to) {
    return guard<uint32_t>(0, [&]() -> uint32_t {
        if (from.c_ptr() == to.c_ptr() || !from.has<CapiComponents>()) return 0;
        CapiComponents* src = tableOf(from);
        CapiComponents* dst = tableOf(to);
        uint32_t n = 0;
        for (const CompEntry& c : src->comps) {
            if (c.engine) continue;
            const CompEntry* have = nullptr;
            for (const CompEntry& d : dst->comps) if (d.name == c.name) { have = &d; break; }
            if (have) {
                if (sameEntry(*have, c)) const_cast<CompEntry*>(have)->flags |= c.flags & ENG_COMPONENT_EDITOR_ADDABLE;
                else
                    LOG_WARN("Kit", "'%s' changed since it was registered in the edited world: the editor keeps the "
                             "first (reopen the project to edit the new one)", c.name.c_str());
                continue;
            }
            CompEntry copy = c;
            copy.id = 0;
            copy.blobs = nullptr;
            std::string why;
            if (installComponent(to, std::move(copy), why)) ++n;
            else LOG_WARN("Kit", "'%s' not registered in the edited world: %s", c.name.c_str(), why.c_str());
        }
        return n;
    });
}

std::vector<EngInternalKitComponent> engInternalKitComponents(flecs::world& w) {
    std::vector<EngInternalKitComponent> out;
    if (!w.has<CapiComponents>()) return out;
    for (const CompEntry& c : tableOf(w)->comps)
        if (!c.engine) out.push_back({c.name.c_str(), c.id, c.size, c.flags, &c.fields});
    return out;
}

bool engInternalAddKitComponent(flecs::world& w, uint64_t entity, uint64_t component) {
    return guard<bool>(false, [&]() -> bool {
        if (!w.has<CapiComponents>() || !ecs_is_alive(w.c_ptr(), entity)) return false;
        for (const CompEntry& c : tableOf(w)->comps) {
            if (c.engine || c.id != component) continue;
            if (ecs_has_id(w.c_ptr(), entity, c.id)) return false;
            ecs_set_id(w.c_ptr(), entity, c.id, c.size, c.defaults.data());
            return true;
        }
        return false;
    });
}
