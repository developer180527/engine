#pragma once
// ── json_read — bounds- and type-safe reads out of nlohmann::json ────────────
//
// EXISTS BECAUSE THE SAME BUG WAS WRITTEN FOUR TIMES. nlohmann's CONST
// `operator[](size_type)` is UNDEFINED BEHAVIOUR out of range. It is not
// `at()`: no bounds check, no exception, no `catch` that can save you. It
// indexes the underlying std::vector directly and hands back a reference to
// nothing, so `j["position"][0]` on an EMPTY array dereferences null.
//
// Found in four places in one pass, all reading a float triple out of a file a
// human can edit:
//   • `scene/entity_serializer.h`   — five sites (position, rotation, scale,
//     clearColor, halfExtent, color), reached from every `.scene` load
//   • `editor/editor_prefs.h`       — `editor.json`, on the project-OPEN path,
//     so the crash means the project cannot be opened at all
//   • `editor/undo_stack.h`         — `desTf`, latent today because its JSON is
//     built in-process, one hand-authored command away from live
//
// And the matching type hazard: `j.value(key, default)` does NOT fall back to
// the default when the key exists with the WRONG type — it throws. So a plain
// read is unsafe in both directions, and the two failure modes hide each other
// (the throw gets there first, so the UB only surfaces once you fix the throw).
//
// NON-FINITE VALUES ARE REJECTED TOO. JSON has no NaN literal, but `1e999`
// parses to +inf through strtod, and an infinite scale or fov propagates into
// every world matrix downstream — corrupting a frame nowhere near the load that
// caused it. Dropping it at the boundary is the only place the bad file is
// still nameable.
//
// The contract everywhere: a missing, wrong-typed, short, or non-finite value
// leaves the destination ALONE. Callers pass a meaningful default in; they
// never get a zero they did not ask for. That matters — a scale of {1,1,0}
// from a two-element array collapses an object to a plane, which is far harder
// to recognise than a value that simply was not overridden.
#include "core/logger.h"
#include <nlohmann/json.hpp>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <utility>

namespace jsonread {

// JSON text for data that was LOADED, never throwing. A cooked scene is binary
// (CBOR), and CBOR text strings are not checked for UTF-8 as they are read, so a
// corrupt file can hand back a string that `dump()` refuses with an exception
// (type_error 316): out of a scene load, on the player's thread. Invalid bytes
// become U+FFFD instead; the file is already corrupt, and the rest of it still
// loads. Found by fuzz_scene_service_test (WO-092).
inline std::string dumpLoaded(const nlohmann::json& j) {
    return j.dump(-1, ' ', false, nlohmann::json::error_handler_t::replace);
}

// JSON text for data being SAVED, never throwing. Every string the C API takes
// is checked for UTF-8 (WO-110), but a kit can still write a component's bytes
// in place (a query's column, a migration's output), and `dump()` would throw
// type_error 316 out of the save. The save goes on, with each bad byte written
// as U+FFFD, and says so: `what` names the file, and the text is unchanged
// whenever the data is UTF-8.
inline std::string dumpSaved(const nlohmann::json& j, int indent, const std::string& what) {
    try {
        return j.dump(indent);
    } catch (const nlohmann::json::type_error& e) {
        if (e.id != 316) throw;
        LOG_WARN("Json", "%s: a string in it is not UTF-8, and its bad bytes are saved as U+FFFD (%s)",
                 what.c_str(), e.what());
        return j.dump(indent, ' ', false, nlohmann::json::error_handler_t::replace);
    }
}

// A float as JSON stores it: the double whose shortest decimal reads back as
// the same float, so 0.12f saves as 0.12, not 0.11999999731779099 (the float
// widened). Read back with get<float>(), it is the same bits (checked here: a
// decimal a hair from the midpoint of two floats keeps the widened form).
// snprintf and strtod, not from_chars: a double's from_chars needs macOS 26.
// Scenes and prefabs save floats through this (WO-142).
inline double savedFloat(float f) {
    if (!std::isfinite(f)) return f;
    char buf[32];
    for (int digits = 1; digits <= 9; ++digits) {
        std::snprintf(buf, sizeof buf, "%.*g", digits, (double)f);
        if (std::strtof(buf, nullptr) != f) continue;
        const double d = std::strtod(buf, nullptr);
        return (float)d == f ? d : (double)f;
    }
    return f;
}

// True (and writes `out`) only for a real, finite number.
inline bool finiteNumber(const nlohmann::json& v, float& out) {
    if (!v.is_number()) return false;
    const float f = v.get<float>();
    if (!std::isfinite(f)) return false;
    out = f;
    return true;
}

// Read up to `count` floats from `j[key]`, which must be an array. Elements
// past the array's end, and elements that are not finite numbers, leave the
// corresponding `out` slot untouched.
inline void readFloats(const nlohmann::json& j, const char* key,
                       float* out, int count) {
    if (!j.is_object() || !j.contains(key)) return;
    const auto& a = j[key];
    if (!a.is_array()) return;
    const int n = (int)a.size() < count ? (int)a.size() : count;
    for (int i = 0; i < n; ++i) {
        float f;
        if (finiteNumber(a[(size_t)i], f)) out[i] = f;
    }
}

// Scalar counterpart: the default survives a missing, wrong-typed or
// non-finite value instead of throwing or propagating an infinity.
inline float readFloat(const nlohmann::json& j, const char* key, float dflt) {
    if (!j.is_object() || !j.contains(key)) return dflt;
    float f;
    return finiteNumber(j[key], f) ? f : dflt;
}

// Integer counterparts, for the same reason `readFloat` exists: `j.value(key,
// 0u)` throws when the key is present with the wrong type, and a `"id": "3"` in
// a hand-edited scene should not be an exception escaping a cook thread.
inline uint64_t readU64(const nlohmann::json& j, const char* key, uint64_t dflt) {
    if (!j.is_object() || !j.contains(key)) return dflt;
    const auto& v = j[key];
    return v.is_number_unsigned() || v.is_number_integer() ? v.get<uint64_t>() : dflt;
}

inline uint32_t readU32(const nlohmann::json& j, const char* key, uint32_t dflt) {
    const uint64_t v = readU64(j, key, dflt);
    return v > 0xFFFFFFFFull ? dflt : (uint32_t)v;
}

// A signed int, or the default. `j.value(key, 0)` on a float converts it, and a
// float out of int's range (`-inf` in a fuzzed scene) is undefined behaviour.
inline int32_t readI32(const nlohmann::json& j, const char* key, int32_t dflt) {
    if (!j.is_object() || !j.contains(key)) return dflt;
    const auto& v = j[key];
    if (v.is_number_unsigned()) { const uint64_t u = v.get<uint64_t>(); return u > 0x7FFFFFFFull ? dflt : (int32_t)u; }
    if (!v.is_number_integer()) return dflt;
    const int64_t s = v.get<int64_t>();
    return s < INT32_MIN || s > INT32_MAX ? dflt : (int32_t)s;
}

// A string, or the default. `j.value(key, std::string{})` has the same throwing
// behaviour on a wrong-typed key.
inline std::string readString(const nlohmann::json& j, const char* key,
                             const std::string& dflt = {}) {
    if (!j.is_object() || !j.contains(key)) return dflt;
    const auto& v = j[key];
    return v.is_string() ? v.get<std::string>() : dflt;
}

// True/false, or the default — `is_boolean()` only, so `"true"` and `1` are
// rejected rather than silently reinterpreted.
inline bool readBool(const nlohmann::json& j, const char* key, bool dflt) {
    if (!j.is_object() || !j.contains(key)) return dflt;
    const auto& v = j[key];
    return v.is_boolean() ? v.get<bool>() : dflt;
}

// Parse, refusing nesting deeper than `maxDepth`. nlohmann parses iteratively,
// but copying a tree is recursive: a .scene with one field nested 100000 deep
// parsed fine and then overflowed the stack when the loader copied it (ASan;
// SIGSEGV in a plain build; BUG-0118). No scene, project or manifest comes
// near 256 levels. Throws nlohmann's parse_error, as parse() does, so the
// callers' catch blocks are unchanged.
template <class Input>
nlohmann::json parseBounded(Input&& in, int maxDepth = 256) {
    bool tooDeep = false;
    nlohmann::json j = nlohmann::json::parse(
        std::forward<Input>(in),
        [&](int depth, nlohmann::json::parse_event_t, nlohmann::json&) {
            if (depth > maxDepth) tooDeep = true;
            return !tooDeep;   // discards from there on, so nothing deep is built
        });
    if (tooDeep)
        throw nlohmann::json::parse_error::create(
            101, 0, "nested more than " + std::to_string(maxDepth) + " levels deep", nullptr);
    return j;
}

} // namespace jsonread
