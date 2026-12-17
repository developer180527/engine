// ── eng.hpp — the engine's C++ API: a header-only wrapper over the C API ─────
// WO-095; DR-0028 (one C API, with C++ as a thin wrapper, for everyone);
// docs/plans/engine-api.md §8.
//
// Everything here is inline over <eng/engine.h> and nothing else: no engine
// C++ header, no flecs, no exported symbol. A program linked with the engine
// and a module built with ENG_CLIENT (eng_client.h) use it the same way, since
// both see the eng* functions as ordinary declarations.
//
//   struct Health { float current = 100, max = 100; };
//   ENG_COMPONENT(Health, "combat.Health",
//                 eng::field("current", &Health::current),
//                 eng::field("max", &Health::max));
//
//   eng::World w = ...;                              // a view, owns nothing
//   auto health  = w.component<Health>();            // Result<Component<Health>>
//   auto e       = w.createEntity("player");         // Result<Entity>
//   e->add(*health, Health{50, 100});
//   eng::Query<eng::WriteMarked<Health>> q(w, *health);
//   q.each([](auto& b) {
//       auto hp = b.template column<0>();
//       for (uint32_t i = 0; i < b.count(); ++i)
//           if (hp[i].current < hp[i].max) hp.write(i).current += 1;   // marks row i
//   });
//
// RULES, the C API's, and what the wrapper adds:
//   * Results, not exceptions: every call that can fail returns eng::Result,
//     with the C error and its message. The header throws nothing and works
//     with -fno-exceptions.
//   * Components are plain data, standard-layout and trivially copyable: their
//     bytes are copied in and out. ENG_COMPONENT describes the fields once; the
//     offsets and the registered defaults come from a default-constructed value.
//   * A WRITE column marks every row (as the C API does). A WRITE_MARKED column
//     gives a mutable element ONLY through write(i), which marks row i, so a
//     write that is not marked cannot be spelled. Contiguous rows are marked in
//     one call.
//   * RAII: Query, System and ChangeStream end what they made when they go.
//     Destroy them before the world goes (a kit, in its on_world_stop). A C kit's
//     queries and systems are also dropped by the engine at its stop, and
//     ending one of those again only sets the last error.
//   * An exception never crosses the C boundary: one leaving a system's function
//     stops that system, and one leaving a kit's constructor or start fails the
//     load or the start, each with an error in the log. A destructor must not
//     throw: that ends the program, as in any C++.
#ifndef ENG_HPP
#define ENG_HPP

#include "engine.h"

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <exception>
#include <memory>
#include <new>
#include <string>
#include <type_traits>
#include <utility>
#include <vector>

namespace eng {

// ── Results ─────────────────────────────────────────────────────────────────
struct Error {
    EngResult   code = ENG_OK;
    std::string message;
};

// The C API's last error, as an Error.
inline Error lastError(EngResult code) {
    if (code == ENG_NOT_READY) return Error{code, "not ready yet: ask again later"};
    const char* m = engGetLastErrorMessage();
    return Error{code, m ? m : ""};
}

// ok(): it happened. pending(): not yet, and not a failure (ENG_NOT_READY): ask
// again later. failed(): an error.
template <class T>
class Result {
public:
    Result(T v) : m_ok(true), m_value(std::move(v)) {}
    Result(Error e) : m_ok(false), m_error(std::move(e)) {}
    explicit operator bool() const { return m_ok; }
    bool ok() const { return m_ok; }
    bool pending() const { return !m_ok && m_error.code == ENG_NOT_READY; }
    bool failed() const { return !m_ok && !pending(); }
    T& operator*() { return m_value; }
    const T& operator*() const { return m_value; }
    T* operator->() { return &m_value; }
    const T* operator->() const { return &m_value; }
    T& value() { return m_value; }
    const Error& error() const { return m_error; }
    EngResult code() const { return m_ok ? ENG_OK : m_error.code; }
private:
    bool  m_ok;
    T     m_value{};
    Error m_error;
};

template <>
class Result<void> {
public:
    Result() = default;
    Result(Error e) : m_ok(false), m_error(std::move(e)) {}
    explicit operator bool() const { return m_ok; }
    bool ok() const { return m_ok; }
    bool pending() const { return !m_ok && m_error.code == ENG_NOT_READY; }
    bool failed() const { return !m_ok && !pending(); }
    const Error& error() const { return m_error; }
    EngResult code() const { return m_ok ? ENG_OK : m_error.code; }
private:
    bool  m_ok = true;
    Error m_error;
};

// A C call's EngResult as a Result<void>, with the message if it failed.
inline Result<void> check(EngResult r) {
    if (r == ENG_OK) return {};
    return lastError(r);
}

namespace detail {
// The engine said no, and still has the object: a handle to it must be kept.
// (Any other answer means it is gone.)
inline bool refused(EngResult r) { return r == ENG_ERROR_REFUSED || r == ENG_ERROR_WRONG_THREAD; }
// A destructor cannot return an error: it logs one. True if it was refused.
inline bool refusedAtEnd(EngResult r, const char* what) {
    if (!refused(r)) return false;
    const std::string text = std::string(what) + " was not ended: " + engGetLastErrorMessage();
    engLog(ENG_LOG_ERROR, "eng.hpp", text.c_str());
    return true;
}
}  // namespace detail

// A small span, so the header needs no C++20.
template <class T>
class Span {
public:
    Span() = default;
    Span(T* p, uint32_t n) : m_p(p), m_n(n) {}
    T& operator[](uint32_t i) const { return m_p[i]; }
    uint32_t size() const { return m_n; }
    T* data() const { return m_p; }
    T* begin() const { return m_p; }
    T* end() const { return m_p + m_n; }
private:
    T*       m_p = nullptr;
    uint32_t m_n = 0;
};

// ── Fields: what a component's bytes mean ───────────────────────────────────
// A field's EngFieldType from its C++ type, where the type says it. Where it
// does not (an EngEntity and an EngBlob are both uint64_t; a BOOL32 is a
// uint32_t), say it: eng::field("target", &T::target, ENG_FIELD_ENTITY).
namespace detail {
template <class M> struct FieldOf { static constexpr bool known = false; };
#define ENG_HPP_FIELD(Type, Code, Count) \
    template <> struct FieldOf<Type> { static constexpr bool known = true; \
        static constexpr EngFieldType type = Code; static constexpr uint32_t count = Count; };
ENG_HPP_FIELD(int8_t,   ENG_FIELD_I8, 1)
ENG_HPP_FIELD(uint8_t,  ENG_FIELD_U8, 1)
ENG_HPP_FIELD(int16_t,  ENG_FIELD_I16, 1)
ENG_HPP_FIELD(uint16_t, ENG_FIELD_U16, 1)
ENG_HPP_FIELD(int32_t,  ENG_FIELD_I32, 1)
ENG_HPP_FIELD(uint32_t, ENG_FIELD_U32, 1)
ENG_HPP_FIELD(int64_t,  ENG_FIELD_I64, 1)
ENG_HPP_FIELD(uint64_t, ENG_FIELD_U64, 1)
ENG_HPP_FIELD(float,    ENG_FIELD_F32, 1)
ENG_HPP_FIELD(double,   ENG_FIELD_F64, 1)
ENG_HPP_FIELD(EngVec3,  ENG_FIELD_VEC3, 1)
ENG_HPP_FIELD(EngQuat,  ENG_FIELD_QUAT, 1)
ENG_HPP_FIELD(float[2], ENG_FIELD_VEC2, 1)
ENG_HPP_FIELD(float[3], ENG_FIELD_VEC3, 1)
ENG_HPP_FIELD(float[4], ENG_FIELD_VEC4, 1)
ENG_HPP_FIELD(float[16], ENG_FIELD_MAT4, 1)
#undef ENG_HPP_FIELD
// char[N]: a fixed string of N bytes, NUL included.
template <std::size_t N> struct FieldOf<char[N]> {
    static constexpr bool known = true;
    static constexpr EngFieldType type = ENG_FIELD_FIXED_STRING;
    static constexpr uint32_t count = (uint32_t)N;
};
}  // namespace detail

namespace detail {
// One value of a field type: its bytes, and whether it is made of floats.
struct FieldShape { uint32_t size; bool floats; };
constexpr FieldShape fieldShape(EngFieldType t) {
    switch (t) {
        case ENG_FIELD_U8: case ENG_FIELD_I8: case ENG_FIELD_FIXED_STRING: return {1, false};
        case ENG_FIELD_U16: case ENG_FIELD_I16: return {2, false};
        case ENG_FIELD_BOOL32: case ENG_FIELD_I32: case ENG_FIELD_U32: return {4, false};
        case ENG_FIELD_ASSET: return {4, false};
        case ENG_FIELD_I64: case ENG_FIELD_U64: case ENG_FIELD_ENTITY: case ENG_FIELD_BLOB: return {8, false};
        case ENG_FIELD_F32: return {4, true};
        case ENG_FIELD_F64: return {8, true};
        case ENG_FIELD_VEC2: return {8, true};
        case ENG_FIELD_VEC3: return {12, true};
        case ENG_FIELD_VEC4: case ENG_FIELD_QUAT: return {16, true};
        case ENG_FIELD_MAT4: return {64, true};
        default: return {0, false};
    }
}
// How many values of `t` the member M holds; 0 when M cannot hold them: its
// size is not a whole number of them, or one is floats and the other is not.
template <class M> constexpr uint32_t fieldCount(EngFieldType t) {
    using E = std::remove_all_extents_t<M>;
    const FieldShape s = fieldShape(t);
    if (!s.size || sizeof(M) % s.size) return 0;
    if (std::is_arithmetic_v<E> && std::is_floating_point_v<E> != s.floats) return 0;
    if (std::is_enum_v<E> && s.floats) return 0;
    if (std::is_floating_point_v<E> && sizeof(E) != (t == ENG_FIELD_F64 ? 8 : 4)) return 0;
    return (uint32_t)(sizeof(M) / s.size);
}
// What a field whose C++ member does not hold its stated type is described as:
// no such type, so it is refused by name and never read.
constexpr EngFieldType kWrongField = 0xFFFFFFFFu;
}  // namespace detail

namespace detail {
// The one value of T that field offsets are measured on and that is
// registered as T's defaults.
//
// Value-initialized with parentheses (`new T()`: zeroed, then the implicit
// default constructor runs the member initializers), not `T v{}`, which is
// aggregate initialization: MSVC (19.4x, x64 and arm64) aggregate-initializes `static const T
// v{}` without a `char label[16] = "kinds"` member's initializer, leaving the
// string empty while other members get theirs (WO-095, CI 46211795338). Built
// once in static storage and never destroyed: T is trivially copyable plain
// data, and kits may read it until their module unloads.
template <class T> const T& prototype() {
    alignas(T) static unsigned char storage[sizeof(T)];
    static const T* const v = ::new (static_cast<void*>(storage)) T();
    return *v;
}
}  // namespace detail

// eng::field("name", &T::member): the type from the member's C++ type.
// eng::field("name", &T::member, ENG_FIELD_ENTITY): the type stated (an
// EngEntity, an EngBlob, a BOOL32), as many as the member holds. A member that
// does not hold that type (a float stated as a VEC3) is refused at
// registration, by name.
template <class T, class M>
struct FieldMaker {
    const char*  name;
    M T::*       member;
    EngFieldType type;
    uint32_t     count;
};
template <class T, class M>
FieldMaker<T, M> field(const char* name, M T::*member) {
    static_assert(detail::FieldOf<M>::known,
                  "this member's type has no EngFieldType of its own: state it, "
                  "eng::field(name, &T::m, ENG_FIELD_...)");
    return {name, member, detail::FieldOf<M>::type, detail::FieldOf<M>::count};
}
template <class T, class M>
FieldMaker<T, M> field(const char* name, M T::*member, EngFieldType type) {
    // An array is count values of `type`; a FIXED_STRING's count is its bytes.
    const uint32_t count = detail::fieldCount<M>(type);
    return {name, member, count ? type : detail::kWrongField, count};
}

// What ENG_COMPONENT specializes: a component's name, revision, flags and fields.
template <class T> struct ComponentInfo;   // not defined: describe T with ENG_COMPONENT

// The engine's own components (eng_components.h): World::component<T>() finds
// them by name, and never registers them.
template <class T> struct EngineComponent { static constexpr const char* name = nullptr; };
template <> struct EngineComponent<EngTransform> { static constexpr const char* name = "core.Transform"; };
template <> struct EngineComponent<EngCamera> { static constexpr const char* name = "core.Camera"; };
template <> struct EngineComponent<EngCharacterController> { static constexpr const char* name = "core.CharacterController"; };
template <> struct EngineComponent<EngCharacterState> { static constexpr const char* name = "core.CharacterState"; };
template <> struct EngineComponent<EngLight> { static constexpr const char* name = "core.Light"; };
template <> struct EngineComponent<EngMeshRenderer> { static constexpr const char* name = "core.MeshRenderer"; };
template <> struct EngineComponent<EngRigidBody> { static constexpr const char* name = "core.RigidBody"; };

namespace detail {
template <class T, class... Ms>
std::vector<EngFieldDesc> describe(const FieldMaker<T, Ms>&... fs) {
    std::vector<EngFieldDesc> out;
    const T& v = prototype<T>();
    auto add = [&](auto const& f) {
        EngFieldDesc d{};
        d.name   = f.name;
        d.type   = f.type;
        d.offset = (uint32_t)(reinterpret_cast<const unsigned char*>(&(v.*(f.member)))
                              - reinterpret_cast<const unsigned char*>(&v));
        d.count  = f.count;
        out.push_back(d);
    };
    (add(fs), ...);
    return out;
}
}  // namespace detail

// Describes T once, at global namespace scope (it specializes
// eng::ComponentInfo<T>; T itself may live in any namespace):
//   ENG_COMPONENT(Health, "combat.Health", eng::field("current", &Health::current), ...)
// Revision 0; ENG_COMPONENT_REVISION states another.
#define ENG_COMPONENT_FLAGS(Type, Name, Revision, Flags, ...)                     \
    template <> struct eng::ComponentInfo<Type> {                                    \
        static constexpr const char* name = Name;                                    \
        static constexpr uint32_t revision = Revision;                               \
        static constexpr uint32_t flags = Flags;                                     \
        static const std::vector<EngFieldDesc>& fields() {                           \
            static const std::vector<EngFieldDesc> f = ::eng::detail::describe<Type>(__VA_ARGS__); \
            return f;                                                                \
        }                                                                            \
    };
#define ENG_COMPONENT_REVISION(Type, Name, Revision, ...) \
    ENG_COMPONENT_FLAGS(Type, Name, Revision, 0u, __VA_ARGS__)
#define ENG_COMPONENT(Type, Name, ...) ENG_COMPONENT_REVISION(Type, Name, 0, __VA_ARGS__)
// Runtime state, never saved with a scene (ENG_COMPONENT_TRANSIENT).
#define ENG_TRANSIENT_COMPONENT(Type, Name, ...) \
    ENG_COMPONENT_FLAGS(Type, Name, 0, ENG_COMPONENT_TRANSIENT, __VA_ARGS__)
// One a designer adds in the editor (ENG_COMPONENT_EDITOR_ADDABLE).
#define ENG_EDITOR_COMPONENT(Type, Name, ...) \
    ENG_COMPONENT_FLAGS(Type, Name, 0, ENG_COMPONENT_EDITOR_ADDABLE, __VA_ARGS__)

// A registered component of type T in one world.
template <class T>
struct Component {
    EngComponent id = 0;
    explicit operator bool() const { return id != 0; }
};

template <class T>
constexpr void checkComponentType() {
    static_assert(std::is_standard_layout_v<T> && std::is_trivially_copyable_v<T>,
                  "a component is plain data: standard-layout and trivially copyable");
    static_assert(std::is_default_constructible_v<T>,
                  "a component is default-constructible: its default value is what "
                  "engAddComponent gives an entity, and where field offsets are read");
}

namespace detail {
// T is the size of the component a handle names: one built by hand, or for
// another world, may not be (BUG-0144).
template <class T> Result<void> checkSize(EngWorld* w, EngComponent c) {
    const EngResult r = engCheckComponentSize(w, c, (uint32_t)sizeof(T));
    if (r == ENG_OK) return {};
    const Error why = lastError(r);
    uint32_t size = 0;   // a real component of another size is refused; else the call's own error
    return Error{engGetComponentSize(w, c, &size) == ENG_OK ? (EngResult)ENG_ERROR_REFUSED : r, why.message};
}
// T's description, built once (ComponentInfo<T>, ENG_COMPONENT): what
// World::component<T>() registers, and what a module declares
// (eng::Components, EngModuleDesc.components).
template <class T> const EngComponentDesc& componentDesc() {
    static const EngComponentDesc d = [] {
        const auto& fields = ComponentInfo<T>::fields();
        EngComponentDesc c = ENG_INIT(EngComponentDesc);
        c.revision    = ComponentInfo<T>::revision;
        c.name        = ComponentInfo<T>::name;
        c.size        = (uint32_t)sizeof(T);
        c.align       = (uint32_t)alignof(T);
        c.fields      = fields.data();
        c.field_count = (uint32_t)fields.size();
        c.defaults    = &prototype<T>();
        c.flags       = ComponentInfo<T>::flags;
        return c;
    }();
    return d;
}
}  // namespace detail

// The components a Kit declares (eng::module): `using Components =
// eng::Components<Door, Key>;` in the Kit. They are in each world before its
// start, and in the editor's edited world from the kit's load, so a designer
// can add them before a first Play. start() finds them with component<T>().
template <class... T> struct Components {};

// ── The world, and its entities ─────────────────────────────────────────────
class World;

class Entity {
public:
    Entity() = default;
    Entity(EngWorld* w, EngEntity id) : m_w(w), m_id(id) {}
    EngEntity id() const { return m_id; }
    EngWorld* world() const { return m_w; }
    explicit operator bool() const { return m_id != 0; }
    bool operator==(const Entity& o) const { return m_w == o.m_w && m_id == o.m_id; }
    bool operator!=(const Entity& o) const { return !(*this == o); }

    bool alive() const { return m_w && m_id && engIsEntityAlive(m_w, m_id); }
    // This handle keeps its id, which is then stale: ask alive().
    Result<void> destroy() { return check(engDestroyEntity(m_w, m_id)); }

    // A parent from another world is refused: two worlds give out the same ids,
    // so the C API would parent to whatever this world has there (WO-112).
    Result<void> setParent(Entity parent) {
        if (parent.m_id && parent.m_w != m_w)
            return Error{ENG_ERROR_INVALID_ARGUMENT, "setParent: the parent is an entity of another world"};
        return check(engSetEntityParent(m_w, m_id, parent.m_id));
    }
    Entity parent() const { return Entity(m_w, engGetEntityParent(m_w, m_id)); }

    // The name the editor shows and scenes save; "" when it has none.
    Result<std::string> name() const {
        uint32_t n = 0;
        EngResult r = engGetEntityName(m_w, m_id, nullptr, 0, &n);
        if (r != ENG_OK) return lastError(r);
        std::string out(n, '\0');
        if (n) {
            r = engGetEntityName(m_w, m_id, out.data(), n + 1, &n);
            if (r != ENG_OK) return lastError(r);
            out.resize(n);
        }
        return out;
    }
    // "" removes it.
    Result<void> setName(const char* name) { return check(engSetEntityName(m_w, m_id, name)); }

    template <class T> bool has(Component<T> c) const {
        return engHasComponent(m_w, m_id, c.id) == ENG_TRUE;
    }
    // Added with `value`, or the registered default.
    template <class T> Result<void> add(Component<T> c) {
        return check(engAddComponent(m_w, m_id, c.id, nullptr, 0));
    }
    template <class T> Result<void> add(Component<T> c, const T& value) {
        if (Result<void> r = detail::checkSize<T>(m_w, c.id); !r) return r;
        return check(engAddComponent(m_w, m_id, c.id, &value, (uint32_t)sizeof(T)));
    }
    template <class T> Result<void> remove(Component<T> c) {
        return check(engRemoveComponent(m_w, m_id, c.id));
    }
    template <class T> Result<T> get(Component<T> c) const {
        T v{};
        const EngResult r = engGetComponent(m_w, m_id, c.id, &v, (uint32_t)sizeof(T));
        if (r != ENG_OK) return lastError(r);
        return v;
    }
    // A set the change stream sees (OnSet).
    template <class T> Result<void> set(Component<T> c, const T& value) {
        return check(engSetComponent(m_w, m_id, c.id, &value, (uint32_t)sizeof(T)));
    }

private:
    EngWorld* m_w = nullptr;
    EngEntity m_id = 0;
};

// A view of an EngWorld: owns nothing. A kit gets one in on_world_start.
class World {
public:
    World() = default;
    explicit World(EngWorld* w) : m_w(w) {}
    EngWorld* get() const { return m_w; }
    explicit operator bool() const { return m_w != nullptr; }
    // The engine this world is in (eng_engine.h says what a kit may do with it).
    Result<EngEngine*> engine() const {
        EngEngine* e = nullptr;
        const EngResult r = engGetWorldEngine(m_w, &e);
        if (r != ENG_OK) return lastError(r);
        return e;
    }

    Result<Entity> createEntity(const char* name = nullptr) {
        EngEntity e = 0;
        const EngResult r = engCreateEntity(m_w, name, &e);
        if (r != ENG_OK) return lastError(r);
        return Entity(m_w, e);
    }
    Entity find(const char* name) const { return Entity(m_w, engFindEntity(m_w, name)); }
    Entity entity(EngEntity id) const { return Entity(m_w, id); }

    // Registered from ENG_COMPONENT's description (registering it again, the
    // same, returns the same id; anything different is refused by name).
    // An engine one (EngCamera, ...) is found by its name instead.
    template <class T> Result<Component<T>> component() {
        checkComponentType<T>();
        if constexpr (EngineComponent<T>::name != nullptr) {
            return findComponent<T>(EngineComponent<T>::name);
        } else {
            return registerComponent<T>();
        }
    }

private:
    template <class T> Result<Component<T>> registerComponent() {
        const auto& fields = ComponentInfo<T>::fields();
        for (const EngFieldDesc& f : fields)
            if (f.type == detail::kWrongField)
                return Error{ENG_ERROR_INVALID_ARGUMENT, std::string(ComponentInfo<T>::name) + ": field '" +
                             (f.name ? f.name : "") + "': its C++ member does not hold the type stated for it"};
        EngComponent id = 0;
        const EngResult r = engRegisterComponent(m_w, &detail::componentDesc<T>(), &id);
        if (r != ENG_OK) return lastError(r);
        return Component<T>{id};
    }

public:
    // One some other code registered (another kit's), by its name. Only T's size
    // is checked: the fields are taken on trust. Prefer
    // describing the other kit's component with ENG_COMPONENT and calling
    // component<T>(): the engine then checks the description against the
    // registered one (layout, fields, defaults) and refuses a mismatch.
    template <class T> Result<Component<T>> findComponent(const char* name) const {
        checkComponentType<T>();
        const EngComponent id = engFindComponent(m_w, name);
        if (!id) return lastError(ENG_ERROR_NOT_FOUND);   // the engine's message names what there is
        if (Result<void> r = detail::checkSize<T>(m_w, id); !r)
            return Error{r.code(), std::string(name) + ": " + r.error().message};
        return Component<T>{id};
    }

    Result<EngBlob> createBlob(const void* bytes, uint32_t size) {
        EngBlob b = 0;
        const EngResult r = engCreateBlob(m_w, bytes, size, &b);
        if (r != ENG_OK) return lastError(r);
        return b;
    }
    // A blob's bytes, valid until it is set again or freed.
    Result<Span<const uint8_t>> blob(EngBlob b) const {
        const void* p = nullptr;
        uint32_t n = 0;
        const EngResult r = engGetBlob(m_w, b, &p, &n);
        if (r != ENG_OK) return lastError(r);
        return Span<const uint8_t>(static_cast<const uint8_t*>(p), n);
    }
    Result<void> setBlob(EngBlob b, const void* bytes, uint32_t size) {
        return check(engSetBlob(m_w, b, bytes, size));
    }

private:
    EngWorld* m_w = nullptr;
};

// ── Exceptions (BUG-0137) ───────────────────────────────────────────────────
namespace detail {
#if defined(__cpp_exceptions) || defined(__EXCEPTIONS) || defined(_CPPUNWIND)
// Runs fn. False, with an error in the log naming who, if it threw.
template <class Fn>
bool contained(const char* kind, const char* who, Fn&& fn) noexcept {
    char text[256];
    try {
        fn();
        return true;
    } catch (const std::exception& e) {
        std::snprintf(text, sizeof text, "%s '%s' threw: %s", kind, who, e.what());
    } catch (...) {
        std::snprintf(text, sizeof text, "%s '%s' threw an exception", kind, who);
    }
    engLog(ENG_LOG_ERROR, "Kit", text);
    return false;
}
#else
template <class Fn>
bool contained(const char*, const char*, Fn&& fn) noexcept { fn(); return true; }
#endif
}  // namespace detail

// ── Owning handles, for a program (a kit gets its world from the engine) ────
// reset() ends the object. If the engine refuses (say, from inside a system) the
// handle is kept and the error says why: call it again later. A destructor that
// is refused can only log it. Already gone is not an error.
// Move-assignment ends what the target held first. If the engine refuses, the
// target still takes the new handle and the source is given the old one, to end
// later: nothing is left without an owner (WO-112).
// What eng::Engine::create starts (EngEngineDesc, eng_engine.h).
struct EngineOptions {
    const char* appName = nullptr;       // NULL: "engine"
    const char* projectPath = nullptr;   // NULL: code-first; set: its cooked main scene runs
    EngPacing   pacing = ENG_PACING_ENGINE;
    // Kits linked into the program (eng_module.h), called back in this order.
    // The descriptions outlive the engine (eng::module's do).
    std::vector<const EngModuleDesc*> modules = {};   // an initializer: {"name"} leaves it out without a warning
};

class Engine {
public:
    Engine() = default;
    static Result<Engine> create(const EngineOptions& o = {}) {
        EngEngineDesc d = ENG_INIT(EngEngineDesc);
        d.api_version = ENG_API_VERSION;
        d.app_name = o.appName;
        d.project_path = o.projectPath;
        d.pacing = o.pacing;
        d.modules = o.modules.empty() ? nullptr : o.modules.data();
        d.module_count = (uint32_t)o.modules.size();
        Engine e;
        const EngResult r = engCreateEngine(&d, &e.m_e);
        if (r != ENG_OK) return lastError(r);
        return e;
    }
    // The program's window (eng_window.h): struct_size is filled in. Before the
    // first step, or the engine starts headless and refuses one.
    Result<EngWindow> openWindow(EngWindowDesc desc) {
        desc.struct_size = (uint32_t)sizeof desc;
        EngWindow w = 0;
        const EngResult r = engCreateWindow(m_e, &desc, &w);
        if (r != ENG_OK) return lastError(r);
        return w;
    }
    // engRun with a C++ frame: fn(Engine&) once a frame, before its step, until
    // quit. A frame that throws is logged and ends the run (requestQuit); the
    // run's result is then that error.
    template <class Fn>
    Result<void> run(Fn&& fn) {
        // Fn is a reference for a named lambda (run(frame)): point at what it names.
        struct Frame { Engine* self; std::remove_reference_t<Fn>* fn; bool threw; };
        Frame f{this, &fn, false};
        const EngResult r = engRun(m_e, [](void* user, EngEngine* e) {
            Frame& fr = *static_cast<Frame*>(user);
            if (!detail::contained("frame", "eng::Engine::run", [&] { (*fr.fn)(*fr.self); })) {
                fr.threw = true;
                engRequestQuit(e);
            }
        }, &f);
        if (r != ENG_OK) return lastError(r);
        if (f.threw) return Error{ENG_ERROR_INTERNAL, "a frame threw: see the log"};
        return {};
    }
    bool running() const { return engIsRunning(m_e) != ENG_FALSE; }
    Result<void> requestQuit() { return check(engRequestQuit(m_e)); }
    Engine(const Engine&) = delete;
    Engine& operator=(const Engine&) = delete;
    Engine(Engine&& o) noexcept : m_e(o.m_e) { o.m_e = nullptr; }
    Engine& operator=(Engine&& o) noexcept {
        if (this != &o) {
            EngEngine* const old = m_e;
            m_e = o.m_e;
            o.m_e = detail::refused(engDestroyEngine(old)) ? old : nullptr;
        }
        return *this;
    }
    ~Engine() { end(); }
    EngEngine* get() const { return m_e; }
    explicit operator bool() const { return m_e != nullptr; }
    Result<void> reset() {
        const EngResult r = engDestroyEngine(m_e);
        if (detail::refused(r)) return lastError(r);
        m_e = nullptr;
        return {};
    }
    // One frame with this delta: the fixed steps it covers, then frame systems.
    Result<EngStepInfo> step(double dt) {
        EngStepInfo info = ENG_INIT(EngStepInfo);
        const EngResult r = engStepWithDelta(m_e, dt, &info);
        if (r != ENG_OK) return lastError(r);
        return info;
    }
private:
    void end() { detail::refusedAtEnd(engDestroyEngine(m_e), "an eng::Engine"); m_e = nullptr; }
    EngEngine* m_e = nullptr;
};

// The engine's world, destroyed when this goes. Destroy the queries, systems
// and streams made in it first.
class OwnedWorld {
public:
    OwnedWorld() = default;
    static Result<OwnedWorld> create(Engine& e) {
        OwnedWorld w;
        EngWorld* p = nullptr;
        const EngResult r = engCreateWorld(e.get(), nullptr, &p);
        if (r != ENG_OK) return lastError(r);
        w.m_w = World(p);
        return w;
    }
    OwnedWorld(const OwnedWorld&) = delete;
    OwnedWorld& operator=(const OwnedWorld&) = delete;
    OwnedWorld(OwnedWorld&& o) noexcept : m_w(o.m_w) { o.m_w = World(); }
    OwnedWorld& operator=(OwnedWorld&& o) noexcept {
        if (this != &o) {
            const World old = m_w;
            m_w = o.m_w;
            o.m_w = detail::refused(engDestroyWorld(old.get())) ? old : World();
        }
        return *this;
    }
    ~OwnedWorld() { end(); }
    Result<void> reset() {
        const EngResult r = engDestroyWorld(m_w.get());
        if (detail::refused(r)) return lastError(r);
        m_w = World();
        return {};
    }
    World& operator*() { return m_w; }
    World* operator->() { return &m_w; }
    operator World() const { return m_w; }
private:
    void end() { detail::refusedAtEnd(engDestroyWorld(m_w.get()), "an eng::OwnedWorld"); m_w = World(); }
    World m_w;
};

// ── Queries ─────────────────────────────────────────────────────────────────
// A query's terms, as types. Read, Write and WriteMarked give a column; With
// and Without only filter.
template <class T> struct Read        { using type = T; static constexpr EngAccess access = ENG_ACCESS_READ;          static constexpr bool column = true; };
template <class T> struct Write       { using type = T; static constexpr EngAccess access = ENG_ACCESS_WRITE;         static constexpr bool column = true; };
template <class T> struct WriteMarked { using type = T; static constexpr EngAccess access = ENG_ACCESS_WRITE_MARKED; static constexpr bool column = true; };
template <class T> struct With        { using type = T; static constexpr EngAccess access = ENG_ACCESS_WITH;          static constexpr bool column = false; };
template <class T> struct Without     { using type = T; static constexpr EngAccess access = ENG_ACCESS_WITHOUT;       static constexpr bool column = false; };

// A WRITE_MARKED column: reading is free, writing marks. write(i) returns the
// mutable element and records row i; contiguous rows are marked in one call
// when the batch ends.
template <class T>
class MarkedColumn {
public:
    MarkedColumn(T* p, uint32_t n, EngQueryIter* it, uint32_t term)
        : m_p(p), m_n(n), m_it(it), m_term(term) {}
    MarkedColumn(const MarkedColumn&) = delete;
    MarkedColumn& operator=(const MarkedColumn&) = delete;
    MarkedColumn(MarkedColumn&& o) noexcept
        : m_p(o.m_p), m_n(o.m_n), m_it(o.m_it), m_term(o.m_term),
          m_first(o.m_first), m_count(o.m_count) { o.m_count = 0; o.m_it = nullptr; }
    ~MarkedColumn() { flush(); }

    const T& operator[](uint32_t i) const { return m_p[i]; }
    uint32_t size() const { return m_n; }
    T& write(uint32_t i) {
        if (m_count && i == m_first + m_count) ++m_count;          // extends the run
        else if (!(m_count && i >= m_first && i < m_first + m_count)) {
            flush();
            m_first = i;
            m_count = 1;
        }
        return m_p[i];
    }
    // Marks every row still pending. Called at the end of the batch.
    void flush() {
        if (m_count && m_it) engMarkChanged(m_it, m_term, m_first, m_count);
        m_count = 0;
    }

private:
    T*            m_p;
    uint32_t      m_n;
    EngQueryIter* m_it;
    uint32_t      m_term;
    uint32_t      m_first = 0, m_count = 0;
};

namespace detail {
template <class Term> struct ColumnOf {
    using type = std::conditional_t<Term::access == ENG_ACCESS_READ,
                                    Span<const typename Term::type>, Span<typename Term::type>>;
};
template <class T> struct ColumnOf<WriteMarked<T>> { using type = MarkedColumn<T>; };

template <std::size_t I, class... Ts> struct Nth;
template <class T, class... Ts> struct Nth<0, T, Ts...> { using type = T; };
template <std::size_t I, class T, class... Ts> struct Nth<I, T, Ts...> { using type = typename Nth<I - 1, Ts...>::type; };
}  // namespace detail

// One batch of a query: count() rows, their entities, and a column per term.
template <class... Terms>
class Batch {
public:
    Batch(EngWorld* w, const EngQueryBatch& b, EngQueryIter* it) : m_w(w), m_b(b), m_it(it) {}
    uint32_t count() const { return m_b.count; }
    Span<const EngEntity> entities() const { return Span<const EngEntity>(m_b.entities, m_b.count); }
    Entity entity(uint32_t i) const { return Entity(m_w, m_b.entities[i]); }
    World world() const { return World(m_w); }

    // Term I's column: Span<const T> for Read, Span<T> for Write (every row is
    // marked), MarkedColumn<T> for WriteMarked.
    template <std::size_t I>
    typename detail::ColumnOf<typename detail::Nth<I, Terms...>::type>::type column() const {
        using Term = typename detail::Nth<I, Terms...>::type;
        static_assert(Term::column, "With and Without terms have no column");
        using T = typename Term::type;
        T* p = static_cast<T*>(m_b.columns[I]);
        if constexpr (Term::access == ENG_ACCESS_WRITE_MARKED)
            return MarkedColumn<T>(p, m_b.count, m_it, (uint32_t)I);
        else if constexpr (Term::access == ENG_ACCESS_READ)
            return Span<const T>(p, m_b.count);
        else
            return Span<T>(p, m_b.count);
    }

private:
    EngWorld*     m_w;
    EngQueryBatch m_b;
    EngQueryIter* m_it;
};

namespace detail {
// One C query. Shared by its Query, the systems made over it and an each()
// that is running: it ends with the last of them.
struct SharedQuery {
    EngWorld* w = nullptr;
    EngQuery  q = 0;
    SharedQuery(EngWorld* w_, EngQuery q_) : w(w_), q(q_) {}
    SharedQuery(const SharedQuery&) = delete;
    SharedQuery& operator=(const SharedQuery&) = delete;
    ~SharedQuery() { if (q) refusedAtEnd(engDestroyQuery(w, q), "an eng::Query"); }
};
}  // namespace detail

// A query over the given terms. Built from the components' handles, in term
// order: Query<Read<A>, Write<B>> q(w, a, b). A system over it keeps it alive,
// so a Query may go before its systems.
template <class... Terms>
class Query {
    static_assert(sizeof...(Terms) >= 1 && sizeof...(Terms) <= 16, "a query has 1 to 16 terms");
public:
    Query() = default;
    Query(World w, Component<typename Terms::type>... cs) : m_w(w.get()) {
        const EngComponent ids[] = {cs.id...};
        const EngAccess access[] = {Terms::access...};
        const uint32_t sizes[] = {Terms::column ? (uint32_t)sizeof(typename Terms::type) : (uint32_t)0 ...};
        EngQueryTerm terms[sizeof...(Terms)];
        for (std::size_t i = 0; i < sizeof...(Terms); ++i) {
            terms[i] = EngQueryTerm{};
            terms[i].component = ids[i];
            terms[i].access = access[i];
            terms[i].size = sizes[i];
        }
        // A column is the component's bytes as T: never of another size.
        (checkColumn<Terms>(cs.id), ...);
        if (m_error.code != ENG_OK) return;
        EngQueryDesc d = ENG_INIT(EngQueryDesc);
        d.term_count = (uint32_t)sizeof...(Terms);
        d.terms = terms;
        EngQuery q = 0;
        const EngResult r = engCreateQuery(m_w, &d, &q);
        if (r != ENG_OK) { m_error = lastError(r); return; }
        m_q = std::make_shared<detail::SharedQuery>(m_w, q);
    }
    Query(const Query&) = delete;
    Query& operator=(const Query&) = delete;
    Query(Query&&) noexcept = default;
    Query& operator=(Query&&) noexcept = default;

    explicit operator bool() const { return m_q != nullptr; }
    const Error& error() const { return m_error; }   // why it was not made
    EngQuery get() const { return m_q ? m_q->q : 0; }
    // Kept, with the error, if the engine refuses (you iterate it through the C
    // API). While a system runs it, or an each() is running, the engine's query
    // ends later, with the last of those.
    Result<void> reset() {
        if (m_q && m_q.use_count() == 1) {
            const EngResult r = engDestroyQuery(m_w, m_q->q);
            if (detail::refused(r)) return lastError(r);
            m_q->q = 0;
        }
        m_q.reset();
        return {};
    }

    // fn(Batch<Terms...>&) per batch. Structural changes made inside wait for
    // the end of the iteration (the C API's rule).
    template <class Fn>
    Result<void> each(Fn&& fn) const {
        EngQueryIter* it = nullptr;
        const std::shared_ptr<detail::SharedQuery> keep = m_q;   // fn may reset this
        EngWorld* const w = m_w;
        const EngResult r = engQueryBegin(w, get(), &it);
        if (r != ENG_OK) return lastError(r);
        // Ended on every way out, an exception from fn included (a kit built
        // with exceptions): an iteration left open keeps the world deferred,
        // refusing clones until it ends and aborting when the world is
        // destroyed.
        struct End {
            EngQueryIter* it;
            ~End() { if (it) (void)engQueryEnd(it); }
        } end{it};
        EngQueryBatch b = ENG_INIT(EngQueryBatch);
        while (engQueryNext(it, &b)) {
            Batch<Terms...> batch(w, b, it);
            fn(batch);
        }
        end.it = nullptr;
        if (const EngResult done = engQueryEnd(it); done != ENG_OK) return lastError(done);
        return {};
    }

private:
    template <class Term> void checkColumn(EngComponent c) {
        if (!Term::column || m_error.code != ENG_OK) return;
        if (Result<void> r = detail::checkSize<typename Term::type>(m_w, c); !r) m_error = r.error();
    }
    friend class System;
    EngWorld*                            m_w = nullptr;
    std::shared_ptr<detail::SharedQuery> m_q;
    Error                                m_error;
};


// ── Systems ─────────────────────────────────────────────────────────────────
struct SystemOptions {
    const char*              name = nullptr;     // namespaced and unique
    EngPhase                 phase = ENG_PHASE_UPDATE;
    std::vector<const char*> runAfter;           // systems of the same phase
};

// What a system's function gets: the step, the tick, and the world.
struct Step {
    double    dt;
    uint64_t  tick;
    World     world;
};

// A system: fn(const Step&, Batch<Terms...>&) per batch of its query, or
// fn(const Step&) once a step with no query. Ends the C system when it goes.
class System {
public:
    System() = default;
    System(const System&) = delete;
    System& operator=(const System&) = delete;
    System(System&& o) noexcept : m_w(o.m_w), m_s(o.m_s), m_fn(std::move(o.m_fn)), m_error(std::move(o.m_error)) { o.m_s = 0; }
    // Refused (another thread): the source is given the old system, and its
    // function with it, to end on the system's own thread (WO-112).
    System& operator=(System&& o) noexcept {
        if (this != &o) {
            EngWorld* const oldW = m_w;
            const EngSystem oldS = m_s;
            std::shared_ptr<Named> oldFn = std::move(m_fn);
            m_w = o.m_w; m_s = o.m_s; m_fn = std::move(o.m_fn); m_error = std::move(o.m_error);
            o.m_s = 0;
            if (oldS && detail::refused(engDestroySystem(oldW, oldS))) {
                o.m_w = oldW; o.m_s = oldS; o.m_fn = std::move(oldFn);
            }
        }
        return *this;
    }
    ~System() { end(); }

    explicit operator bool() const { return m_s != 0; }
    const Error& error() const { return m_error; }
    // Also from inside its own function, which still runs to its end. Kept, with
    // the error, if the engine refuses.
    Result<void> reset() {
        if (m_s) {
            const EngResult r = engDestroySystem(m_w, m_s);
            if (detail::refused(r)) return lastError(r);
        }
        m_s = 0;
        m_fn.reset();
        return {};
    }

    template <class... Terms, class Fn>
    static System over(World w, const Query<Terms...>& q, const SystemOptions& o, Fn fn) {
        struct Holder : Named {
            Fn fn;
            explicit Holder(Fn f) : fn(std::move(f)) {}
            static void run(const EngSystemContext* ctx, const EngQueryBatch* b) noexcept {
                // Held while it runs: fn may end its own System.
                const std::shared_ptr<Named> keep = static_cast<Named*>(ctx->user)->shared_from_this();
                Holder& h = static_cast<Holder&>(*keep);
                contain(ctx, h, [&] {
                    Step s{ctx->delta_seconds, ctx->tick, World(ctx->world)};
                    Batch<Terms...> batch(ctx->world, *b, ctx->iter);
                    h.fn(s, batch);
                });
            }
        };
        // A Query that was refused, reset or never built has no query: a
        // system over it would be run with no batch (BUG-0160).
        // Refused, with the query's own reason when it has one.
        if (!q.m_q || !q.m_q->q) {
            System s;
            s.m_error = q.m_error.code != ENG_OK
                            ? Error{q.m_error.code, "the query was not made: " + q.m_error.message}
                            : Error{ENG_ERROR_INVALID_ARGUMENT, "the query was not made (refused, reset or never built)"};
            return s;
        }
        return make(w, q.m_q, o, std::shared_ptr<Named>(new Holder(std::move(fn)),
                                                         [](Named* p) { delete static_cast<Holder*>(p); }),
                    &Holder::run);
    }
    template <class Fn>
    static System every(World w, const SystemOptions& o, Fn fn) {
        struct Holder : Named {
            Fn fn;
            explicit Holder(Fn f) : fn(std::move(f)) {}
            static void run(const EngSystemContext* ctx, const EngQueryBatch*) noexcept {
                const std::shared_ptr<Named> keep = static_cast<Named*>(ctx->user)->shared_from_this();
                Holder& h = static_cast<Holder&>(*keep);
                contain(ctx, h, [&] { h.fn(Step{ctx->delta_seconds, ctx->tick, World(ctx->world)}); });
            }
        };
        return make(w, nullptr, o, std::shared_ptr<Named>(new Holder(std::move(fn)),
                                                   [](Named* p) { delete static_cast<Holder*>(p); }),
                    &Holder::run);
    }

private:
    struct Named : std::enable_shared_from_this<Named> {
        EngSystem id = 0;
        char      name[64] = "";
        std::shared_ptr<detail::SharedQuery> query;
    };
    // The function's call; a throw stops its system.
    template <class Call>
    static void contain(const EngSystemContext* ctx, const Named& h, Call&& call) noexcept {
        if (!detail::contained("system", h.name, call)) engDestroySystem(ctx->world, h.id);
    }
    // Refused (another thread): the engine still runs the function, so it is
    // left alive for good rather than freed under it.
    void end() {
        if (m_s && detail::refusedAtEnd(engDestroySystem(m_w, m_s), "an eng::System"))
            (void)new std::shared_ptr<Named>(std::move(m_fn));
        m_s = 0;
        m_fn.reset();
    }
    static System make(World w, std::shared_ptr<detail::SharedQuery> q, const SystemOptions& o, std::shared_ptr<Named> holder,
                       EngSystemFn run) {
        System s;
        s.m_w = w.get();
        EngSystemDesc d = ENG_INIT(EngSystemDesc);
        d.phase = o.phase;
        d.name = o.name;
        d.query = q ? q->q : 0;
        d.fn = run;
        d.user = holder.get();
        if (o.name) std::snprintf(holder->name, sizeof holder->name, "%s", o.name);
        d.run_after = o.runAfter.empty() ? nullptr : o.runAfter.data();
        d.run_after_count = (uint32_t)o.runAfter.size();
        const EngResult r = engCreateSystem(s.m_w, &d, &s.m_s);
        if (r != ENG_OK) { s.m_error = lastError(r); s.m_s = 0; return s; }
        holder->id = s.m_s;
        holder->query = std::move(q);
        s.m_fn = std::move(holder);
        return s;
    }

    EngWorld*             m_w = nullptr;
    EngSystem             m_s = 0;
    std::shared_ptr<Named> m_fn;   // the function; lives as long as the system
    Error                 m_error;
};

// ── The change stream ───────────────────────────────────────────────────────
class ChangeStream {
public:
    ChangeStream() = default;
    template <class T>
    ChangeStream(World w, Component<T> c) : m_w(w.get()) {
        const EngResult r = engSubscribeChanges(m_w, c.id, &m_s);
        if (r != ENG_OK) { m_error = lastError(r); m_s = 0; }
    }
    ChangeStream(const ChangeStream&) = delete;
    ChangeStream& operator=(const ChangeStream&) = delete;
    ChangeStream(ChangeStream&& o) noexcept : m_w(o.m_w), m_s(o.m_s), m_error(std::move(o.m_error)) { o.m_s = 0; }
    // Refused (another thread): the source is given the old stream (WO-112).
    ChangeStream& operator=(ChangeStream&& o) noexcept {
        if (this != &o) {
            EngWorld* const oldW = m_w;
            const EngChangeStream oldS = m_s;
            m_w = o.m_w; m_s = o.m_s; m_error = std::move(o.m_error);
            o.m_s = 0;
            if (oldS && detail::refused(engUnsubscribeChanges(oldW, oldS))) { o.m_w = oldW; o.m_s = oldS; }
        }
        return *this;
    }
    ~ChangeStream() { end(); }

    explicit operator bool() const { return m_s != 0; }
    const Error& error() const { return m_error; }
    Result<void> reset() {
        if (m_s) {
            const EngResult r = engUnsubscribeChanges(m_w, m_s);
            if (detail::refused(r)) return lastError(r);
        }
        m_s = 0;
        return {};
    }

    // Everything pending, merged (one entry per entity), oldest first.
    Result<std::vector<EngChange>> read() {
        std::vector<EngChange> out;
        EngChange buf[256];
        for (;;) {
            uint32_t n = 256;
            const EngResult r = engReadChanges(m_w, m_s, buf, &n);
            if (r != ENG_OK) return lastError(r);
            out.insert(out.end(), buf, buf + n);
            if (n < 256) return out;
        }
    }

private:
    void end() {
        if (m_s) detail::refusedAtEnd(engUnsubscribeChanges(m_w, m_s), "an eng::ChangeStream");
        m_s = 0;
    }
    EngWorld*       m_w = nullptr;
    EngChangeStream m_s = 0;
    Error           m_error;
};

// ── Modules: a C++ kit as a class ───────────────────────────────────────────
// Kit is default-constructible, with
//   Result<void> start(World)   at each world start (on_world_start)
//   void         stop(World)    at each world stop (on_world_stop)
// One Kit object lives from load to unload. What it keeps for one world goes in
// a nested type named PerWorld, made new for each world and destroyed after its
// stop; start and stop are then given it:
//   struct PerWorld { eng::System system; int score = 0; };
//   Result<void> start(World, PerWorld&);   void stop(World, PerWorld&);
// World::engine() is the engine: quit, monitors, the window. In the module's engModuleEntry:
//   if (engClientLoad(get_proc, NULL) != ENG_OK) return NULL;
//   return eng::module<MyKit>("mykit", "1.0");
// One description per Kit type, which keeps its own copy of the name and the
// version, so any strings will do. Asked again with the same name, it is the
// same description; with another name it is NULL, and the error is logged: one
// Kit type is one module (WO-112).
namespace detail {
template <class Kit, class = void> struct HasPerWorld : std::false_type {};
template <class Kit> struct HasPerWorld<Kit, std::void_t<typename Kit::PerWorld>> : std::true_type {};
// Kit::Components as the description's list; none without it.
template <class List> struct Declared;
template <class... T> struct Declared<Components<T...>> {
    static const EngComponentDesc* const* list(uint32_t& n) {
        (checkComponentType<T>(), ...);
        static const EngComponentDesc* const all[sizeof...(T) + 1] = {&componentDesc<T>()..., nullptr};
        n = (uint32_t)sizeof...(T);
        return n ? all : nullptr;
    }
};
template <class Kit, class = void> struct KitDeclares {
    static const EngComponentDesc* const* list(uint32_t& n) { n = 0; return nullptr; }
};
template <class Kit> struct KitDeclares<Kit, std::void_t<typename Kit::Components>> : Declared<typename Kit::Components> {};
}  // namespace detail
template <class Kit>
const EngModuleDesc* module(const char* name, const char* version = nullptr) {
    struct Glue {
        static const char*& label() { static const char* s = ""; return s; }
        static EngResult load(EngEngine*, void** state) noexcept {
            Kit* k = nullptr;
            if (!detail::contained("kit", label(), [&] { k = new (std::nothrow) Kit(); })) return ENG_ERROR_INTERNAL;
            if (!k) return ENG_ERROR_OUT_OF_MEMORY;
            *state = k;
            return ENG_OK;
        }
        static void unload(EngEngine*, void* state) noexcept { delete static_cast<Kit*>(state); }
        static EngResult start(EngWorld* w, void* state, void** worldState) noexcept {
            EngResult out = ENG_ERROR_INTERNAL;
            detail::contained("kit", label(), [&] {
                if constexpr (detail::HasPerWorld<Kit>::value) {
                    using Data = typename Kit::PerWorld;
                    std::unique_ptr<Data> data(new (std::nothrow) Data());
                    if (!data) { out = ENG_ERROR_OUT_OF_MEMORY; return; }
                    Result<void> r = static_cast<Kit*>(state)->start(World(w), *data);
                    out = r ? ENG_OK : r.code();
                    if (r) *worldState = data.release();
                } else {
                    (void)worldState;
                    Result<void> r = static_cast<Kit*>(state)->start(World(w));
                    out = r ? ENG_OK : r.code();
                }
            });
            return out;
        }
        static void stop(EngWorld* w, void* state, void* worldState) noexcept {
            if constexpr (detail::HasPerWorld<Kit>::value) {
                auto* data = static_cast<typename Kit::PerWorld*>(worldState);
                if (!data) return;
                detail::contained("kit", label(), [&] { static_cast<Kit*>(state)->stop(World(w), *data); });
                detail::contained("kit", label(), [&] { delete data; });
            } else {
                (void)worldState;
                detail::contained("kit", label(), [&] { static_cast<Kit*>(state)->stop(World(w)); });
            }
        }
    };
    static EngModuleDesc d = [] {
        EngModuleDesc m{};
        m.struct_size = (uint32_t)sizeof(EngModuleDesc);
        m.api_version = ENG_API_VERSION;
        m.on_load = &Glue::load;
        m.on_unload = &Glue::unload;
        m.on_world_start = &Glue::start;
        m.on_world_stop = &Glue::stop;
        m.components = detail::KitDeclares<Kit>::list(m.component_count);
        return m;
    }();
    static std::string ownName, ownVersion;
    const std::string asked = name ? name : "";
    if (d.name && ownName != asked) {
        const std::string text = "eng::module: this Kit is already the module '" + ownName + "'; '" + asked +
                                 "' is refused (one Kit type is one module)";
        engLog(ENG_LOG_ERROR, "eng.hpp", text.c_str());
        return nullptr;
    }
    ownName = asked;
    ownVersion = version ? version : "";
    Glue::label() = ownName.c_str();
    d.name = name ? ownName.c_str() : nullptr;
    d.version = version ? ownVersion.c_str() : nullptr;
    return &d;
}

}  // namespace eng

#endif  // ENG_HPP
