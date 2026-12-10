#pragma once
#include <flecs.h>

// ── WorldQueryCache ─────────────────────────────────────────────────────────
// Caches a flecs query per world. Query construction does real work
// (allocation + archetype matching) — building one per frame or per call is
// the kind of overhead that hides in profiles. This caches by world pointer
// and rebuilds only when the world changes.
//
// AND IT IS A CACHED QUERY, which flecs does not make by default: a query
// built without an entity or a system is uncached, and every iteration then
// searches every table holding its first term. With a tenth of 50 000 objects
// parented (a table per parent) that search was most of the frame's
// extraction and of the PrevTransform copy (frame-graph.md, stage 0). A cached
// query keeps its matched tables, updated as tables are made: the price is
// paid once per new table, which is what a query reused every frame wants.
//
// LIFETIME RULE: call reset() when a world you've queried gets destroyed
// (e.g. the play-mode snapshot world on simulation stop). A new world can be
// allocated at the SAME address, which would otherwise false-match against a
// dangling query. The runtime resets its caches in stopSimulation; anything
// holding its own cache against the sim world must do the same.
template <typename... Comps>
class WorldQueryCache {
public:
    flecs::query<Comps...>& get(flecs::world& w) {
        return get(w, [](auto&) {});
    }

    // Same, for a query that needs extra terms (`.with(...)`, `.without(...)`).
    // `customize` runs ONCE per world, at build time — not per iteration — so
    // the cost it guards against is exactly the one this class exists for.
    template <typename Fn>
    flecs::query<Comps...>& get(flecs::world& w, Fn&& customize) {
        ecs_world_t* ptr = w.c_ptr();
        if (ptr != m_world) {
            auto b = w.template query_builder<Comps...>();
            customize(b);
            b.cached();
            m_query = b.build();
            m_world = ptr;
        }
        return m_query;
    }

    void reset() {
        m_world = nullptr;
        m_query = flecs::query<Comps...>{};
    }

private:
    ecs_world_t*           m_world = nullptr;
    flecs::query<Comps...> m_query{};
};
