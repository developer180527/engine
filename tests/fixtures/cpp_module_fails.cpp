// cpp_module_fails: a C++ kit on eng.hpp whose start() fails AFTER it made a
// query, for cpp_kit_host_test (a kit failing half-way through its start).
//
// The engine does not call on_world_stop after a failed on_world_start: it
// drops what the kit made and lets the world go. The kit's Query member still
// names that world, and ends it when the kit object goes at unload, or when
// the next start() assigns a new one.
#define ENG_CLIENT_IMPLEMENTATION
#include <eng/eng_client.h>
#include <eng/eng.hpp>

namespace {
struct Health {
    float current = 100.0f;
    float max = 100.0f;
};
}  // namespace

ENG_COMPONENT(Health, "combat.Health",
              eng::field("current", &Health::current),
              eng::field("max", &Health::max))

namespace {

struct FailingKit {
    eng::Query<eng::Read<Health>> query;

    eng::Result<void> start(eng::World w) {
        auto health = w.component<Health>();
        if (!health) return health.error();
        query = eng::Query<eng::Read<Health>>(w, *health);
        return eng::Error{ENG_ERROR_REFUSED, "fails on purpose, after making its query"};
    }
    void stop(eng::World) { query.reset(); }
};

}  // namespace

ENG_MODULE_EXPORT const EngModuleDesc* engModuleEntry(EngGetProcFn get_proc) {
    if (engClientLoad(get_proc, nullptr) != ENG_OK) return nullptr;
    return eng::module<FailingKit>("fails", "1.0");
}
