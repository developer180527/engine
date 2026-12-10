// ── change_stream_torture_test — change streams against a provider's copy ────
// (WO-072; the open-addressing index and partial reads of WO-155 stage 0.)
//
// Random writes of every kind a stream must see, in random order, with
// subscribers joining and leaving and reading at random sizes. The oracle is
// what a provider keeps: a copy of which entities have the component and the
// version of each it last read. Per change read:
//   ADDED    the copy does not hold it, and the world has it
//   CHANGED  the copy holds it, and the world still has it
//   REMOVED  the copy holds it, and the world no longer has it
// After a full drain (a read returning fewer than asked): the copy is exactly
// the world's set, and every write since is reported (each entity's version in
// the copy is the world's). Over-reporting is allowed and counted, not failed.
//
// Writes: set (adding or not), modified with no change, in place declared one
// at a time, as a batch and as a query's column, remove, delete (with its
// subtree, so ids recycle), create (bare, with it, under a parent), reparent
// and unparent (a follow-parent stream must see the child), deferred blocks,
// and writes between the parts of one partial read.
//
//   change_stream_torture_test quick          20 seeds x 3 000 operations
//   change_stream_torture_test <seeds> <ops>  and the generation-retirement case
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <random>
#include <set>
#include <string>
#include <vector>

#include <flecs.h>

#include "components/change_stream.h"

namespace {

struct Pos { float v = 0; uint32_t tag = 0; };
struct Vel { float v = 0; };

int g_failures = 0;
uint64_t g_overReports = 0, g_changesRead = 0, g_drains = 0;

void fail(uint32_t seed, int op, const std::string& what) {
    if (g_failures < 25) std::printf("  FAIL  seed %u op %d: %s\n", seed, op, what.c_str());
    ++g_failures;
}

struct Live {
    bool hasPos = false;
    uint64_t valueVer = 0, parentVer = 0;
    flecs::entity_t parent = 0;
};

struct Sub {
    changes::StreamId id = 0;
    bool follow = false;
    std::map<flecs::entity_t, std::pair<uint64_t, uint64_t>> copy;   // entity -> (valueVer, parentVer) read
};

struct Torture {
    uint32_t seed;
    std::mt19937 rng;
    flecs::world w;
    std::map<flecs::entity_t, Live> live;
    std::vector<Sub> subs;
    int op = 0;
    bool draining = false;   // no subscribe or unsubscribe under a Sub& being read

    explicit Torture(uint32_t s) : seed(s), rng(s) {
        w.component<Pos>();
        w.component<Vel>();
    }

    uint32_t rnd(uint32_t n) { return n ? std::uniform_int_distribution<uint32_t>(0, n - 1)(rng) : 0; }
    bool chance(uint32_t pct) { return rnd(100) < pct; }

    flecs::entity_t pick() {
        if (live.empty()) return 0;
        auto it = live.begin();
        std::advance(it, rnd(uint32_t(live.size())));
        return it->first;
    }
    flecs::entity_t pickWithPos() {
        for (int tries = 0; tries < 8; ++tries) {
            const flecs::entity_t e = pick();
            if (e && live[e].hasPos) return e;
        }
        return 0;
    }
    bool isDescendant(flecs::entity_t e, flecs::entity_t of) {   // e under `of` (or e == of)
        for (flecs::entity_t x = e; x; x = live.count(x) ? live[x].parent : 0)
            if (x == of) return true;
        return false;
    }
    flecs::id_t posId() { return w.id<Pos>(); }

    // ── the model's side of each write ──
    void wrote(flecs::entity_t e) { ++live[e].valueVer; }
    void destroyModel(flecs::entity_t e) {
        std::vector<flecs::entity_t> kids;
        for (auto& [k, l] : live) if (l.parent == e) kids.push_back(k);
        for (flecs::entity_t k : kids) destroyModel(k);
        live.erase(e);
    }

    // ── one random write ──
    void write() {
        const uint32_t r = rnd(100);
        if (r < 14 || live.size() < 20) {   // create
            flecs::entity e = w.entity();
            Live l;
            if (chance(30) && !live.empty()) {
                const flecs::entity_t p = pick();
                e.child_of(p);
                l.parent = p;
            }
            if (chance(70)) { e.set<Pos>({float(rnd(1000)), 0}); l.hasPos = true; l.valueVer = 1; }
            if (chance(30)) e.set<Vel>({1.0f});
            live[e.id()] = l;
            if (live.size() > 400) destroy(pick());
        } else if (r < 30) {                // set
            const flecs::entity_t e = pick();
            w.entity(e).set<Pos>({float(rnd(1000)), uint32_t(op)});
            live[e].hasPos = true;
            wrote(e);
        } else if (r < 42) {                // in place, declared
            const flecs::entity_t e = pickWithPos();
            if (!e) return;
            w.entity(e).get_mut<Pos>().v += 1.0f;
            changes::markChanged<Pos>(w.entity(e));
            wrote(e);
        } else if (r < 47) {                // a batch, declared at once
            std::vector<flecs::entity_t> es;
            for (int i = 0; i < 1 + int(rnd(40)); ++i)
                if (const flecs::entity_t e = pickWithPos()) {
                    w.entity(e).get_mut<Pos>().v -= 1.0f;
                    es.push_back(e);
                }
            if (changes::Streams* s = changes::Streams::of(w.c_ptr()); s && !es.empty())
                s->changed(posId(), es.data(), uint32_t(es.size()));
            for (flecs::entity_t e : es) wrote(e);
        } else if (r < 49) {                // a query's column, declared per batch
            auto q = w.query<Pos>();
            changes::Marks<Pos> marks(w);
            q.run([&](flecs::iter& it) {
                while (it.next()) {
                    auto p = it.field<Pos>(0);
                    for (auto i : it) { p[i].v *= 0.5f; wrote(it.entity(i).id()); }
                    marks.column(it);
                }
            });
        } else if (r < 52) {                // modified with no change: over-report allowed
            if (const flecs::entity_t e = pickWithPos()) w.entity(e).modified<Pos>();
        } else if (r < 58) {                // Vel only: not Pos's change
            if (const flecs::entity_t e = pick()) w.entity(e).set<Vel>({float(op)});
        } else if (r < 66) {                // remove
            const flecs::entity_t e = pickWithPos();
            if (!e) return;
            w.entity(e).remove<Pos>();
            live[e].hasPos = false;
        } else if (r < 76) {                // delete, with its subtree
            destroy(pick());
        } else if (r < 86) {                // reparent
            const flecs::entity_t e = pick(), p = pick();
            if (!e || !p || isDescendant(p, e)) return;
            if (live[e].parent == p) return;
            w.entity(e).child_of(p);
            live[e].parent = p;
            ++live[e].parentVer;
        } else if (r < 90) {                // unparent
            const flecs::entity_t e = pick();
            if (!e || !live[e].parent) return;
            w.entity(e).remove(flecs::ChildOf, flecs::Wildcard);
            live[e].parent = 0;
            ++live[e].parentVer;
        } else if (r < 96) {                // a deferred block of distinct entities
            std::set<flecs::entity_t> used;
            std::vector<std::pair<int, flecs::entity_t>> plan;
            for (int i = 0; i < 1 + int(rnd(12)); ++i) {
                const flecs::entity_t e = pick();
                if (!e || used.count(e)) continue;
                bool underUsed = false;   // a deleted ancestor would take it along
                for (flecs::entity_t u : used) if (isDescendant(e, u) || isDescendant(u, e)) underUsed = true;
                if (underUsed) continue;
                used.insert(e);
                plan.push_back({int(rnd(3)), e});
            }
            w.defer_begin();
            for (auto& [kind, e] : plan) {
                if (kind == 0) w.entity(e).set<Pos>({2.0f, uint32_t(op)});
                else if (kind == 1) w.entity(e).remove<Pos>();
                else w.entity(e).destruct();
            }
            w.defer_end();
            for (auto& [kind, e] : plan) {
                if (kind == 0) { live[e].hasPos = true; wrote(e); }
                else if (kind == 1) live[e].hasPos = false;
                else destroyModel(e);
            }
        } else if (!draining) {             // subscribe or unsubscribe
            changes::Streams& s = changes::Streams::ensure(w.c_ptr());
            if (subs.size() < 4 && (subs.size() < 2 || chance(50))) {
                Sub n;
                n.follow = chance(50);
                n.id = s.subscribe(posId(), n.follow);
                subs.push_back(n);
                drain(subs.back(), 0);   // it starts with everything as ADDED
            } else if (subs.size() > 1) {
                const uint32_t i = rnd(uint32_t(subs.size()));
                s.unsubscribe(subs[i].id);
                s.unsubscribe(subs[i].id);   // twice is safe
                subs.erase(subs.begin() + i);
            }
        }
    }

    void destroy(flecs::entity_t e) {
        if (!e) return;
        w.entity(e).destruct();
        destroyModel(e);
    }

    // ── a read, checked change by change ──
    void apply(Sub& s, const changes::Change& c) {
        ++g_changesRead;
        const auto it = live.find(c.entity);
        const bool has = it != live.end() && it->second.hasPos && w.is_alive(c.entity) &&
                         w.entity(c.entity).has<Pos>();
        if (it != live.end() && it->second.hasPos != (w.is_alive(c.entity) && w.entity(c.entity).has<Pos>()))
            fail(seed, op, "the model and the world disagree on an entity (a test bug)");
        const bool held = s.copy.count(c.entity) != 0;
        char buf[160];
        switch (c.kind) {
        case changes::Kind::Added:
            if (held || !has) {
                std::snprintf(buf, sizeof buf, "ADDED for %llx: held %d, has %d", (unsigned long long)c.entity, held, has);
                fail(seed, op, buf);
            }
            break;
        case changes::Kind::Changed:
            if (!held || !has) {
                std::snprintf(buf, sizeof buf, "CHANGED for %llx: held %d, has %d", (unsigned long long)c.entity, held, has);
                fail(seed, op, buf);
            }
            break;
        case changes::Kind::Removed:
            if (!held || has) {
                std::snprintf(buf, sizeof buf, "REMOVED for %llx: held %d, has %d", (unsigned long long)c.entity, held, has);
                fail(seed, op, buf);
            }
            s.copy.erase(c.entity);
            return;
        }
        if (has) {
            const std::pair<uint64_t, uint64_t> now{it->second.valueVer, s.follow ? it->second.parentVer : 0};
            if (held && s.copy[c.entity] == now) ++g_overReports;
            s.copy[c.entity] = now;
        }
    }

    // Reads until the stream is empty, `interleave`: writes between the parts.
    void drain(Sub& s, int interleave) {
        changes::Streams* st = changes::Streams::of(w.c_ptr());
        const uint32_t cap = 1 + rnd(chance(50) ? 4 : 64);
        std::vector<changes::Change> buf(cap);
        draining = true;
        struct Done { bool& d; ~Done() { d = false; } } done{draining};
        for (int guard = 0;; ++guard) {
            const uint32_t n = st->read(s.id, buf.data(), cap);
            for (uint32_t i = 0; i < n; ++i) apply(s, buf[i]);
            if (n < cap) break;
            if (guard > 1000000) { fail(seed, op, "a read never ends"); return; }
            // Writes between the first parts only: a writer that outpaces its
            // reader (a column write marks everything) keeps it reading forever.
            if (guard < 3) for (int k = 0; k < interleave; ++k) write();
            st = changes::Streams::of(w.c_ptr());
        }
        ++g_drains;
        check(s);
    }

    // After a full drain: the copy is the world, every write reported.
    void check(const Sub& s) {
        size_t want = 0;
        for (auto& [e, l] : live) {
            if (!l.hasPos) continue;
            ++want;
            const auto c = s.copy.find(e);
            if (c == s.copy.end()) {
                char b[96];
                std::snprintf(b, sizeof b, "drained: %llx has Pos and was never reported", (unsigned long long)e);
                fail(seed, op, b);
                continue;
            }
            const std::pair<uint64_t, uint64_t> now{l.valueVer, s.follow ? l.parentVer : 0};
            if (c->second != now) {
                char b[160];
                std::snprintf(b, sizeof b, "drained: %llx written (v%llu p%llu) but read at (v%llu p%llu), follow %d",
                              (unsigned long long)e, (unsigned long long)now.first, (unsigned long long)now.second,
                              (unsigned long long)c->second.first, (unsigned long long)c->second.second, s.follow);
                fail(seed, op, b);
            }
        }
        if (s.copy.size() != want) {
            char b[96];
            std::snprintf(b, sizeof b, "drained: the copy holds %zu, the world %zu", s.copy.size(), want);
            fail(seed, op, b);
        }
        if (changes::Streams::of(w.c_ptr())->pending(s.id) != 0) fail(seed, op, "drained, yet pending");
    }

    void run(int ops) {
        changes::Streams& s = changes::Streams::ensure(w.c_ptr());
        Sub first;
        first.follow = true;
        first.id = s.subscribe(posId(), true);
        subs.push_back(first);
        for (op = 0; op < ops && g_failures < 25; ++op) {
            write();
            if (chance(8) && !subs.empty()) {
                Sub& sub = subs[rnd(uint32_t(subs.size()))];
                drain(sub, chance(25) ? 1 + int(rnd(3)) : 0);
            }
        }
        for (Sub& sub : subs) drain(sub, 0);
    }
};

// DR-0042: one slot reused past its 16-bit generation between two reads. Each
// entity is made and deleted unseen (added then removed: nothing); a live one
// beside them stays exactly as read.
void generations(uint32_t seed) {
    flecs::world w;
    w.component<Pos>();
    changes::Streams& s = changes::Streams::ensure(w.c_ptr());
    const changes::StreamId sid = s.subscribe(w.id<Pos>());
    flecs::entity keep = w.entity().set<Pos>({1, 0});
    changes::Change c[4];
    s.read(sid, c, 4);
    std::set<flecs::entity_t> ids;
    for (int i = 0; i < 70000; ++i) {
        flecs::entity e = w.entity().set<Pos>({0, uint32_t(i)});
        if (i % 7000 == 0) ids.insert(e.id());
        e.destruct();
    }
    keep.set<Pos>({2, 0});
    uint32_t n = 0, got = 0;
    bool onlyKeep = true;
    while ((n = s.read(sid, c, 4)) > 0) {
        for (uint32_t i = 0; i < n; ++i) onlyKeep &= c[i].entity == keep.id() && c[i].kind == changes::Kind::Changed;
        got += n;
        if (n < 4) break;
    }
    if (!(got == 1 && onlyKeep)) {
        std::printf("  FAIL  seed %u: 70 000 made and deleted unseen: %u changes read, only the kept one %d\n", seed, got,
                    onlyKeep);
        ++g_failures;
    } else {
        std::printf("  ok    70 000 made and deleted between two reads: nothing of them, the kept one CHANGED\n");
    }
}

}  // namespace

int main(int argc, char** argv) {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    const bool quick = argc > 1 && std::strcmp(argv[1], "quick") == 0;
    const int seeds = quick ? 20 : argc > 1 ? std::atoi(argv[1]) : 200;
    const int ops = quick ? 3000 : argc > 2 ? std::atoi(argv[2]) : 20000;
    std::printf("change_stream_torture_test: %d seeds x %d operations\n", seeds, ops);
    for (int i = 0; i < seeds && g_failures < 25; ++i) {
        Torture t(0xC0FFEEu + uint32_t(i) * 7919u);
        t.run(ops);
    }
    std::printf("  %llu changes read over %llu drains, %llu over-reported (allowed)\n",
                (unsigned long long)g_changesRead, (unsigned long long)g_drains, (unsigned long long)g_overReports);
    if (!quick) generations(1);
    if (g_failures) {
        std::printf("change_stream_torture_test: %d FAILURE(S)\n", g_failures);
        return 1;
    }
    std::printf("change_stream_torture_test: all passed\n");
    return 0;
}
