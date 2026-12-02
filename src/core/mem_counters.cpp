#include "core/mem_counters.h"

#include <cstdlib>
#include <new>

#include "core/memory/mem.h"

namespace prof {
MemCounters& memCounters() {
    static MemCounters c;   // atomics only — no allocation in construction
    return c;
}
} // namespace prof

// ── mem::SystemNewScope (mem.h says why) ─────────────────────────────────────
// The depth lives HERE, not beside the operators in global_new.cpp, so that
// using a scope (engine::threads::start does, on every thread) never pulls the
// engine's operator new into an image that defines its own — libeng does
// (capi/eng_global_new.cpp). constinit: no dynamic initialisation, so reading
// it from another file is a plain TLS load, not a call through a TLS wrapper.
namespace mem {
constinit thread_local int t_systemNewDepth = 0;
SystemNewScope::SystemNewScope()  { ++t_systemNewDepth; }
SystemNewScope::~SystemNewScope() { --t_systemNewDepth; }
bool systemNewActive() { return t_systemNewDepth > 0; }
} // namespace mem
