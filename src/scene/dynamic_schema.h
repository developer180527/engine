#pragma once
// ── dynamic_schema — a scene schema for a component known only at run time ───
// WO-073. SchemaBuilder<T> (component_schema.h) describes a C++ type through
// member pointers. A component registered through the C API
// (engRegisterComponent) has no C++ type: only a size and a list of fields at
// byte offsets. This builds the same ComponentSchema from that list, so such a
// component is saved, loaded and cooked with scenes like any engine one.
//
// The reading rules are SchemaBuilder's: a field missing, of the wrong type,
// out of range or not finite keeps the component's default, and the rest
// loads. An entity field saves the target's stable id and is linked once the
// whole scene exists. Not packed (no `pack`): the cooker keeps such a
// component as CBOR, which the packed loader reads.
//
// Field types here are the C API's (EngFieldType); asset fields are refused
// before this is reached. A blob field holds a handle into the world's
// DynamicBlobStore (below): saved as its bytes in base64, loaded into a new
// blob whose handle the field then holds.
//
// The schema is the process's, and a component's flecs id is each world's
// own: every Play in the editor is a fresh world, and the edited world is
// another. So the schema never holds an id. It looks the component up by name
// in the entity's world (DynamicComponentIds), and in a world that has not
// registered it, the data is kept as an unknown component, saved back
// unchanged, and handed back when the component is registered there.
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <limits>
#include <memory>
#include <stdexcept>
#include <string>
#include <unordered_map>
#include <vector>

#include <flecs.h>
#include <nlohmann/json.hpp>

#include "scene/component_schema.h"
#include "scene/unknown_components.h"

namespace EntitySerde {

// Where a world keeps the bytes behind blob fields. The C API's store
// (src/capi/eng_world.cpp) implements it and sets DynamicBlobsRef on the
// world, so a schema (process-wide) finds the store of the entity's own world.
class DynamicBlobStore {
public:
    virtual ~DynamicBlobStore() = default;
    // The bytes of blob h; false for 0 or a handle that is not live.
    virtual bool bytes(uint64_t h, const uint8_t*& p, uint32_t& n) const = 0;
    // A new blob nobody holds yet; 0 when it cannot be made.
    virtual uint64_t create(const uint8_t* p, uint32_t n) = 0;
};
struct DynamicBlobsRef { std::shared_ptr<DynamicBlobStore> store; };

// Which run-time component each name is in this world, a singleton the C API
// (src/capi/eng_world.cpp) keeps. Not there: not registered in this world.
struct DynamicComponentIds {
    std::vector<std::pair<std::string, flecs::entity_t>> byName;
    flecs::entity_t find(const std::string& name) const {
        for (const auto& [n, id] : byName) if (n == name) return id;
        return 0;
    }
};
inline flecs::entity_t dynamicIdIn(flecs::world_t* w, const std::string& name) {
    const flecs::world fw(w);
    const DynamicComponentIds* d = fw.try_get<DynamicComponentIds>();
    return d ? d->find(name) : 0;
}

struct DynamicField {
    std::string name;
    uint32_t    type   = 0;   // EngFieldType
    uint32_t    offset = 0;
    uint32_t    count  = 1;   // values; for FixedString, bytes
};

// What each run-time component's bytes mean, in this world: a singleton the C
// API keeps beside the ids above, transient components included. A scripting
// provider reads and writes components through it (WO-110).
struct DynamicLayout {
    std::string               name;
    flecs::entity_t           id = 0;
    uint32_t                  size = 0;
    std::vector<DynamicField> fields;
    std::vector<uint8_t>      defaults;
};
struct DynamicLayouts {
    std::unordered_map<std::string, std::shared_ptr<const DynamicLayout>> byName;
};
inline const DynamicLayout* dynamicLayoutIn(const flecs::world& w, const char* name) {
    const DynamicLayouts* d = w.try_get<DynamicLayouts>();
    if (!d) return nullptr;
    const auto it = d->byName.find(name);
    return it == d->byName.end() ? nullptr : it->second.get();
}

namespace dyn {
// EngFieldType values (eng_world.h), repeated so this header needs no C API.
enum : uint32_t {
    Bool32 = 0, I32, U32, I64, U64, F32, F64, Vec3, Quat, Entity, Asset, FixedString,
    U8, I8, U16, I16, Vec2, Vec4, Mat4, Blob
};
// Bytes one value takes; 0 for a type this cannot hold.
inline uint32_t valueSize(uint32_t t) {
    switch (t) {
        case Bool32: case I32: case U32: case F32: return 4;
        case I64: case U64: case F64: case Entity: case Blob: return 8;
        case U8: case I8: case FixedString: return 1;
        case U16: case I16: return 2;
        case Vec2: return 8;
        case Vec3: return 12;
        case Vec4: case Quat: return 16;
        case Mat4: return 64;
        default: return 0;
    }
}
inline uint32_t floatsOf(uint32_t t) {
    switch (t) { case Vec2: return 2; case Vec3: return 3; case Vec4: case Quat: return 4;
                 case Mat4: return 16; case F32: return 1; default: return 0; }
}
inline FieldType schemaType(uint32_t t) {
    switch (t) {
        case Bool32: return FieldType::Bool;  case I8: return FieldType::I8;
        case U8: return FieldType::U8;        case I16: return FieldType::I16;
        case U16: return FieldType::U16;      case I32: return FieldType::I32;
        case U32: return FieldType::U32;      case I64: return FieldType::I64;
        case U64: return FieldType::U64;      case F32: return FieldType::F32;
        case F64: return FieldType::F64;      case Vec2: return FieldType::Vec2;
        case Vec3: return FieldType::Vec3;    case Vec4: return FieldType::Vec4;
        case Quat: return FieldType::Quat;    case Mat4: return FieldType::Mat4;
        case FixedString: case Blob: return FieldType::String;   // a blob is a base64 string on disk
        default: return FieldType::Entity;
    }
}

// RFC 4648 base64, with padding.
inline std::string base64(const uint8_t* p, size_t n) {
    static const char k[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string out;
    out.reserve((n + 2) / 3 * 4);
    for (size_t i = 0; i < n; i += 3) {
        const uint32_t v = (uint32_t)p[i] << 16 | (i + 1 < n ? (uint32_t)p[i + 1] << 8 : 0u) | (i + 2 < n ? p[i + 2] : 0u);
        out += k[v >> 18 & 63];
        out += k[v >> 12 & 63];
        out += i + 1 < n ? k[v >> 6 & 63] : '=';
        out += i + 2 < n ? k[v & 63] : '=';
    }
    return out;
}
// false for anything that is not canonical padded base64.
inline bool unbase64(const std::string& s, std::vector<uint8_t>& out) {
    out.clear();
    if (s.size() % 4) return false;
    auto val = [](char c) -> int {
        if (c >= 'A' && c <= 'Z') return c - 'A';
        if (c >= 'a' && c <= 'z') return c - 'a' + 26;
        if (c >= '0' && c <= '9') return c - '0' + 52;
        if (c == '+') return 62;
        if (c == '/') return 63;
        return -1;
    };
    out.reserve(s.size() / 4 * 3);
    for (size_t i = 0; i < s.size(); i += 4) {
        const bool last = i + 4 == s.size();
        const int a = val(s[i]), b = val(s[i + 1]);
        const int c = (last && s[i + 2] == '=') ? -2 : val(s[i + 2]);
        const int d = (last && s[i + 3] == '=') ? -2 : val(s[i + 3]);
        if (a < 0 || b < 0 || c == -1 || d == -1 || (c == -2 && d != -2)) return false;
        const uint32_t v = (uint32_t)a << 18 | (uint32_t)b << 12 | (uint32_t)(c < 0 ? 0 : c) << 6 | (uint32_t)(d < 0 ? 0 : d);
        out.push_back((uint8_t)(v >> 16));
        if (c >= 0) out.push_back((uint8_t)(v >> 8));
        if (d >= 0) out.push_back((uint8_t)v);
    }
    return true;
}

template <class I> inline void writeInt(uint8_t* p, const nlohmann::json& v) {
    if (v.is_number_unsigned()) {
        const uint64_t u = v.get<uint64_t>();
        if (u <= (uint64_t)std::numeric_limits<I>::max()) { const I x = (I)u; std::memcpy(p, &x, sizeof x); }
    } else if (v.is_number_integer()) {
        const int64_t s = v.get<int64_t>();
        if constexpr (std::is_signed_v<I>) {
            if (s >= (int64_t)std::numeric_limits<I>::min() && s <= (int64_t)std::numeric_limits<I>::max()) {
                const I x = (I)s; std::memcpy(p, &x, sizeof x); }
        } else if (s >= 0 && (uint64_t)s <= (uint64_t)std::numeric_limits<I>::max()) {
            const I x = (I)s; std::memcpy(p, &x, sizeof x); }
    }
}
template <class I> inline nlohmann::json readInt(const uint8_t* p) { I x; std::memcpy(&x, p, sizeof x); return x; }

// One value of type t at p, as JSON.
inline nlohmann::json saveValue(uint32_t t, const uint8_t* p) {
    switch (t) {
        case Bool32: { uint32_t b; std::memcpy(&b, p, 4); return b != 0; }
        case I8:  return readInt<int8_t>(p);   case U8:  return readInt<uint8_t>(p);
        case I16: return readInt<int16_t>(p);  case U16: return readInt<uint16_t>(p);
        case I32: return readInt<int32_t>(p);  case U32: return readInt<uint32_t>(p);
        case I64: return readInt<int64_t>(p);  case U64: return readInt<uint64_t>(p);
        case F64: { double d; std::memcpy(&d, p, 8); return d; }
        case F32: { float f; std::memcpy(&f, p, 4); return jsonread::savedFloat(f); }
        default: {
            nlohmann::json a = nlohmann::json::array();
            for (uint32_t i = 0; i < floatsOf(t); ++i) { float f; std::memcpy(&f, p + 4 * i, 4); a.push_back(jsonread::savedFloat(f)); }
            return a;
        }
    }
}
// One value of type t from JSON into p; anything unreadable leaves p as it was.
inline void loadValue(uint32_t t, uint8_t* p, const nlohmann::json& v) {
    switch (t) {
        case Bool32: if (v.is_boolean()) { const uint32_t b = v.get<bool>() ? 1u : 0u; std::memcpy(p, &b, 4); } return;
        case I8:  writeInt<int8_t>(p, v); return;   case U8:  writeInt<uint8_t>(p, v); return;
        case I16: writeInt<int16_t>(p, v); return;  case U16: writeInt<uint16_t>(p, v); return;
        case I32: writeInt<int32_t>(p, v); return;  case U32: writeInt<uint32_t>(p, v); return;
        case I64: writeInt<int64_t>(p, v); return;  case U64: writeInt<uint64_t>(p, v); return;
        case F64: if (v.is_number()) { const double d = v.get<double>(); if (std::isfinite(d)) std::memcpy(p, &d, 8); } return;
        case F32: if (v.is_number()) { const float f = v.get<float>(); if (std::isfinite(f)) std::memcpy(p, &f, 4); } return;
        default: {
            // As SchemaBuilder (jsonread::readFloats): an array; as many
            // elements as it has, up to the type's; each a finite number, or
            // that element keeps what it held. Before, a short array or one bad
            // element left the whole vector untouched (review, 2026-11-28).
            const uint32_t n = floatsOf(t);
            if (!v.is_array()) return;
            const size_t have = v.size() < n ? v.size() : n;
            for (size_t i = 0; i < have; ++i) {
                if (!v[i].is_number()) continue;
                const float f = v[i].get<float>();
                if (std::isfinite(f)) std::memcpy(p + 4 * i, &f, 4);
            }
        }
    }
}
} // namespace dyn

// The schema for the component `name` of `size` bytes, saved under `name`
// (also its key on disk). `defaults` (size bytes, or empty: zero) is what a load starts
// from when the entity does not have the component yet.
inline ComponentSchema dynamicSchema(const std::string& name, uint32_t revision,
                                     uint32_t size, std::vector<DynamicField> fields,
                                     std::vector<uint8_t> defaults) {
    ComponentSchema s;
    s.name = name;
    s.key = name;
    s.revision = revision;
    if (defaults.size() != size) defaults.assign(size, 0);
    for (const DynamicField& f : fields) {
        FieldInfo fi;
        fi.name = f.name;
        fi.type = dyn::schemaType(f.type);
        fi.count = f.type == dyn::FixedString ? 1 : f.count;
        s.fields.push_back(fi);
    }
    s.has = [name](flecs::entity e) {
        const flecs::entity_t id = dynamicIdIn(e.world().c_ptr(), name);
        return id && ecs_has_id(e.world().c_ptr(), e.id(), id);
    };
    s.remove = [name](flecs::entity e) {
        if (const flecs::entity_t id = dynamicIdIn(e.world().c_ptr(), name)) ecs_remove_id(e.world().c_ptr(), e.id(), id);
    };

    s.save = [name, size, fields](flecs::entity e, nlohmann::json& out, const SerdeContext&) {
        const flecs::entity_t id = dynamicIdIn(e.world().c_ptr(), name);
        const uint8_t* b = static_cast<const uint8_t*>(ecs_get_id(e.world().c_ptr(), e.id(), id));
        out = nlohmann::json::object();
        if (!b) return;
        for (const DynamicField& f : fields) {
            const uint8_t* p = b + f.offset;
            if (f.type == dyn::FixedString) {
                out[f.name] = std::string(reinterpret_cast<const char*>(p), strnlen(reinterpret_cast<const char*>(p), f.count));
                continue;
            }
            if (f.type == dyn::Blob) {
                uint64_t h; std::memcpy(&h, p, 8);
                const DynamicBlobsRef* ref = e.world().try_get<DynamicBlobsRef>();
                const uint8_t* bp = nullptr; uint32_t bn = 0;
                out[f.name] = (h && ref && ref->store && ref->store->bytes(h, bp, bn)) ? dyn::base64(bp, bn) : std::string();
                continue;
            }
            const uint32_t vs = dyn::valueSize(f.type);
            auto one = [&](const uint8_t* q) -> nlohmann::json {
                if (f.type != dyn::Entity) return dyn::saveValue(f.type, q);
                uint64_t target; std::memcpy(&target, q, 8);
                return target && ecs_is_alive(e.world().c_ptr(), target)
                     ? stableIdOf(flecs::entity(e.world(), target)) : (uint64_t)0;
            };
            if (f.count <= 1) { out[f.name] = one(p); continue; }
            nlohmann::json a = nlohmann::json::array();
            for (uint32_t i = 0; i < f.count; ++i) a.push_back(one(p + i * vs));
            out[f.name] = std::move(a);
        }
    };

    s.load = [name, revision, size, fields, defaults](flecs::entity e, const nlohmann::json& in, SerdeContext& ctx) {
        if (!in.is_object()) throw std::runtime_error("not an object");
        flecs::world_t* w = e.world().c_ptr();
        const flecs::entity_t id = dynamicIdIn(w, name);
        if (!id) {
            // Not registered in this world yet: kept as it would be saved, its
            // revision marked again (the load above took the marker off).
            nlohmann::json kept = in;
            if (revision) kept[kRevisionKey] = revision;
            if (!e.has<UnknownComponents>()) e.set<UnknownComponents>({});
            e.get_mut<UnknownComponents>().blobs[name] = kept.dump();
            return;
        }
        std::vector<uint8_t> b = defaults;
        if (const void* have = ecs_get_id(w, e.id(), id)) std::memcpy(b.data(), have, size);
        // A load of this component alone (undo restoring it) brings no list
        // of references: it owns one, resolved once the component is set, or
        // an entity field is left naming nothing (BUG-0263).
        const bool ownRefs = beginEntityRefs(ctx);
        try {
            for (const DynamicField& f : fields) {
                auto it = in.find(f.name);
                if (it == in.end()) continue;
                uint8_t* p = b.data() + f.offset;
                if (f.type == dyn::FixedString) {
                    if (!it->is_string()) continue;
                    const std::string str = it->get<std::string>();
                    std::memset(p, 0, f.count);
                    std::memcpy(p, str.data(), std::min<size_t>(str.size(), f.count - 1));
                    continue;
                }
                if (f.type == dyn::Blob) {
                    // A new blob from the text; the field then holds it, and the
                    // one it held before is freed (the store's OnSet does both).
                    std::vector<uint8_t> bytes;
                    if (!it->is_string() || !dyn::unbase64(it->get<std::string>(), bytes)) continue;
                    uint64_t h = 0;
                    if (!bytes.empty()) {
                        const DynamicBlobsRef* ref = e.world().try_get<DynamicBlobsRef>();
                        if (!ref || !ref->store) continue;   // no store in this world: keep what is there
                        h = ref->store->create(bytes.data(), (uint32_t)bytes.size());
                        if (!h) continue;
                    }
                    std::memcpy(p, &h, 8);
                    continue;
                }
                const uint32_t vs = dyn::valueSize(f.type);
                auto one = [&](uint32_t index, const nlohmann::json& v) {
                    uint8_t* q = p + index * vs;
                    if (f.type != dyn::Entity) { dyn::loadValue(f.type, q, v); return; }
                    std::memset(q, 0, 8);   // never a flecs id from another world or session
                    const uint64_t sid = u64From(JsonValue{&v});   // signed or unsigned, as SchemaBuilder reads it
                    if (!sid) return;
                    if (const flecs::entity_t k = knownEntity(ctx, sid)) { std::memcpy(q, &k, 8); return; }
                    const uint32_t at = f.offset + index * 8;
                    deferEntityRef(ctx, e, sid, [id, at](flecs::entity o, flecs::entity target) {
                        flecs::world_t* ow = o.world().c_ptr();
                        if (void* c = ecs_get_mut_id(ow, o.id(), id)) {
                            const uint64_t t = target.id();
                            std::memcpy(static_cast<uint8_t*>(c) + at, &t, 8);
                            ecs_modified_id(ow, o.id(), id);
                        }
                    });
                };
                if (f.count <= 1) { one(0, *it); continue; }
                if (!it->is_array()) continue;
                for (uint32_t i = 0; i < f.count && i < it->size(); ++i) one(i, (*it)[i]);
            }
            ecs_set_id(w, e.id(), id, size, b.data());
        } catch (...) { endEntityRefs(ctx, e.world(), ownRefs); throw; }
        endEntityRefs(ctx, e.world(), ownRefs);
    };
    return s;
}

} // namespace EntitySerde
