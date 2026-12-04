// native_torture_host — hostile C and C++ code against the C API, one case per
// process. scripts/native_torture.py starts one of these for each case and says
// what happened to the engine and to a well-behaved system beside it.
//
//   native_torture_host --list | <case>
//
// A case is named group_what. The wild_ group breaks memory or the process
// directly: native code can, and no engine can stop it. Those show what it
// looks like; they are not bugs to fix.
#include <eng/engine.h>
#include <eng/eng_world.h>

#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <limits>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

namespace {

EngEngine* E = nullptr;
EngWorld* W = nullptr;
EngComponent C = 0;        // torture.Value: one float
EngComponent B = 0;        // torture.Blob: one blob
EngEntity WITNESS = 0;
std::atomic<int> g_witness{0};
int g_ok = 0, g_refused = 0;
const float kNan = std::numeric_limits<float>::quiet_NaN(), kInf = std::numeric_limits<float>::infinity();

// What the engine said to one call.
EngResult said(const char* what, EngResult r) {
    r == ENG_OK ? ++g_ok : ++g_refused;
    std::printf("CALL %s -> %d\n", what, r);
    return r;
}
char* dupText(const char* s) { const size_t n = std::strlen(s) + 1; return static_cast<char*>(std::memcpy(std::malloc(n), s, n)); }
template <class T> T* junkPtr(uintptr_t v) { return reinterpret_cast<T*>(v); }

EngQuery makeQuery(EngAccess a) {
    EngQueryTerm t[] = {{C, a, (uint32_t)(a == ENG_ACCESS_WITH || a == ENG_ACCESS_WITHOUT ? 0 : 4), 0}};
    EngQueryDesc d = ENG_INIT(EngQueryDesc); d.term_count = 1; d.terms = t;
    EngQuery q = 0; engCreateQuery(W, &d, &q); return q;
}
EngEntity makeEntity() { EngEntity e = 0; engCreateEntity(W, nullptr, &e); engAddComponent(W, e, C, nullptr, 0); return e; }
EngSystem makeSystem(const char* name, EngSystemFn fn, void* user = nullptr, EngQuery q = 0, EngPhase p = ENG_PHASE_FIXED_UPDATE) {
    EngSystemDesc d = ENG_INIT(EngSystemDesc); d.phase = p; d.name = name; d.fn = fn; d.user = user; d.query = q;
    EngSystem s = 0; said(name, engCreateSystem(W, &d, &s)); return s;
}
void step(int n) { for (int i = 0; i < n; ++i) engStepWithDelta(E, 1.0 / 60, nullptr); }
EngResult registerNamed(const char* name, uint32_t size, uint32_t align, const EngFieldDesc* f, uint32_t n) {
    EngComponentDesc d = ENG_INIT(EngComponentDesc);
    d.name = name; d.size = size; d.align = align; d.fields = f; d.field_count = n;
    EngComponent id = 0; return engRegisterComponent(W, &d, &id);
}
// fn on 4 threads at once, while the main thread steps the engine or not.
void onThreads(bool stepping, const std::function<void(int)>& fn) {
    std::atomic<int> left{4};
    std::vector<std::thread> ts;
    for (int t = 0; t < 4; ++t) ts.emplace_back([&, t] { for (int i = 0; i < 2000; ++i) fn(t); --left; });
    while (stepping && left) step(1);
    for (auto& t : ts) t.join();
}

struct Case { const char* name; void (*run)(); };
#define CASE(n) {#n, [] 
const Case kCases[] = {
// ── Null and junk arguments ──
CASE(args_null_everything) {
    engCreateEngine(nullptr, nullptr); engDestroyEngine(nullptr); engIsRunning(nullptr); engRequestQuit(nullptr);
    said("step", engStep(nullptr, nullptr)); said("stepdelta", engStepWithDelta(nullptr, 1, nullptr));
    said("run", engRun(nullptr, nullptr, nullptr)); said("cap", engSetFrameCap(nullptr, 0, 0));
    said("world", engCreateWorld(nullptr, nullptr, nullptr)); engDestroyWorld(nullptr);
    said("pump", engPumpEvents(nullptr)); said("wait", engWaitEvents(nullptr, 0));
    said("entity", engCreateEntity(nullptr, nullptr, nullptr)); engDestroyEntity(nullptr, 0); engIsEntityAlive(nullptr, 0);
    said("clone", engCloneEntity(nullptr, 0, nullptr, nullptr)); engFindEntity(nullptr, nullptr);
    said("name", engGetEntityName(nullptr, 0, nullptr, 0, nullptr)); said("setname", engSetEntityName(nullptr, 0, nullptr));
    said("parent", engSetEntityParent(nullptr, 0, 0)); engGetEntityParent(nullptr, 0);
    said("stable", engGetEntityStableId(nullptr, 0, nullptr)); engFindEntityByStableId(nullptr, nullptr);
    said("register", engRegisterComponent(nullptr, nullptr, nullptr)); engFindComponent(nullptr, nullptr);
    said("add", engAddComponent(nullptr, 0, 0, nullptr, 0)); said("remove", engRemoveComponent(nullptr, 0, 0));
    engHasComponent(nullptr, 0, 0); said("get", engGetComponent(nullptr, 0, 0, nullptr, 0));
    said("set", engSetComponent(nullptr, 0, 0, nullptr, 0)); said("query", engCreateQuery(nullptr, nullptr, nullptr));
    engDestroyQuery(nullptr, 0); said("begin", engQueryBegin(nullptr, 0, nullptr)); engQueryNext(nullptr, nullptr);
    engQueryEnd(nullptr); engMarkChanged(nullptr, 0, 0, 0); said("blob", engCreateBlob(nullptr, nullptr, 0, nullptr));
    said("getblob", engGetBlob(nullptr, 0, nullptr, nullptr)); said("setblob", engSetBlob(nullptr, 0, nullptr, 0));
    said("system", engCreateSystem(nullptr, nullptr, nullptr)); engDestroySystem(nullptr, 0);
    said("sub", engSubscribeChanges(nullptr, 0, nullptr)); engUnsubscribeChanges(nullptr, 0);
    said("read", engReadChanges(nullptr, 0, nullptr, nullptr)); engGetProc(nullptr); engLog(99, nullptr, nullptr);
    said("sound", engPlaySound(nullptr, nullptr, nullptr)); said("soundat", engPlaySoundAt(nullptr, nullptr, {0, 0, 0}, nullptr));
    said("stop", engStopSound(nullptr, 0)); said("anim", engPlayAnimation(nullptr, 0, nullptr, 0));
    said("loop", engSetAnimationLooping(nullptr, 0, 1)); engGetAnimationDuration(nullptr, 0, nullptr); engNavReady(nullptr);
    said("path", engNavFindPath(nullptr, {}, {}, nullptr, 9, nullptr)); said("project", engNavProject(nullptr, {}, nullptr));
    said("ray", engRaycast(nullptr, nullptr, 9, nullptr)); said("contacts", engGetContacts(nullptr, nullptr, nullptr));
    said("econtacts", engGetEntityContacts(nullptr, 0, nullptr, nullptr)); said("move", engMoveCharacter(nullptr, 0, 0, 0));
    said("jump", engJumpCharacter(nullptr, 0, 0)); said("action", engGetActionState(nullptr, nullptr, nullptr));
    said("look", engReadLookDelta(nullptr, nullptr, nullptr)); said("cursor", engSetCursorCaptured(nullptr, 1));
    said("line", engDrawLine(nullptr, {}, {}, {})); said("sphere", engDrawSphere(nullptr, {}, 1, {})); said("box", engDrawBox(nullptr, {}, {}, {}));
}},
CASE(args_null_outputs_real_world) {
    const EngEntity e = makeEntity();
    said("entity", engCreateEntity(W, nullptr, nullptr)); said("clone", engCloneEntity(W, e, nullptr, nullptr));
    engFindEntity(W, nullptr); said("name", engGetEntityName(W, e, nullptr, 100, nullptr));
    said("stable", engGetEntityStableId(W, e, nullptr)); engFindEntityByStableId(W, nullptr);
    said("register", engRegisterComponent(W, nullptr, nullptr)); engFindComponent(W, nullptr);
    said("get", engGetComponent(W, e, C, nullptr, 4)); said("set", engSetComponent(W, e, C, nullptr, 4));
    said("query", engCreateQuery(W, nullptr, nullptr)); said("begin", engQueryBegin(W, makeQuery(ENG_ACCESS_READ), nullptr));
    said("blob", engCreateBlob(W, nullptr, 16, nullptr)); said("getblob", engGetBlob(W, 0, nullptr, nullptr));
    said("system", engCreateSystem(W, nullptr, nullptr)); said("sub", engSubscribeChanges(W, C, nullptr));
    said("read", engReadChanges(W, 0, nullptr, nullptr)); said("sound", engPlaySound(W, nullptr, nullptr));
    said("anim", engPlayAnimation(W, e, nullptr, 0)); said("path", engNavFindPath(W, {}, {}, nullptr, 9, nullptr));
    said("project", engNavProject(W, {}, nullptr)); said("ray", engRaycast(W, nullptr, 9, nullptr));
    said("contacts", engGetContacts(W, nullptr, nullptr)); said("econtacts", engGetEntityContacts(W, e, nullptr, nullptr));
    said("action", engGetActionState(W, nullptr, nullptr)); said("look", engReadLookDelta(W, nullptr, nullptr));
}},
CASE(args_struct_size) {
    for (uint32_t size : {0u, 1u, 4u, 7u, 4096u, 0xffffffffu}) {
        EngQueryTerm t[] = {{C, ENG_ACCESS_READ, 4, 0}};
        EngQueryDesc q = ENG_INIT(EngQueryDesc); q.term_count = 1; q.terms = t; q.struct_size = size;
        EngQuery qo = 0; said("query", engCreateQuery(W, &q, &qo));
        EngSystemDesc s = ENG_INIT(EngSystemDesc); s.name = "torture.size"; s.struct_size = size;
        s.fn = [](const EngSystemContext*, const EngQueryBatch*) {};
        EngSystem so = 0; said("system", engCreateSystem(W, &s, &so)); engDestroySystem(W, so);
        EngComponentDesc c = ENG_INIT(EngComponentDesc); c.name = "torture.size"; c.size = 4; c.align = 4; c.struct_size = size;
        EngComponent co = 0; said("component", engRegisterComponent(W, &c, &co));
        EngStepInfo i = ENG_INIT(EngStepInfo); i.struct_size = size;
        if (size <= sizeof i) said("step", engStepWithDelta(E, 1.0 / 60, &i));
        EngActionState a = ENG_INIT(EngActionState); a.struct_size = size;
        if (size <= sizeof a) said("action", engGetActionState(W, "x", &a));
        EngEngineDesc ed = ENG_INIT(EngEngineDesc); ed.api_version = ENG_API_VERSION; ed.struct_size = size;
        EngEngine* e2 = nullptr; said("engine", engCreateEngine(&ed, &e2)); if (e2) engDestroyEngine(e2);
    }
}},
CASE(args_reserved_and_flags) {
    EngQueryTerm t[] = {{C, 77, 4, 2}};
    EngQueryDesc q = ENG_INIT(EngQueryDesc); q.term_count = 1; q.terms = t; EngQuery qo = 0;
    said("access", engCreateQuery(W, &q, &qo));
    for (uint32_t n : {0u, 17u, 1000000u, 0xffffffffu}) { q.term_count = n; said("terms", engCreateQuery(W, &q, &qo)); }
    q.term_count = 5; q.terms = nullptr; said("noterms", engCreateQuery(W, &q, &qo));
    EngSystemDesc s = ENG_INIT(EngSystemDesc); s.name = "torture.s"; said("nofn", engCreateSystem(W, &s, nullptr));
    s.fn = [](const EngSystemContext*, const EngQueryBatch*) {}; s.phase = 99; EngSystem so = 0;
    said("phase", engCreateSystem(W, &s, &so)); s.phase = 0; s.query = 12345; said("query", engCreateSystem(W, &s, &so));
    s.query = 0; s.run_after_count = 3; said("runafter", engCreateSystem(W, &s, &so));
    const char* none[] = {nullptr, "torture.s"}; s.run_after = none; s.run_after_count = 2; said("runafternull", engCreateSystem(W, &s, &so));
}},
CASE(args_component_schemas) {
    EngFieldDesc over[] = {{"a", ENG_FIELD_MAT4, 0, 0, 0}};
    said("field past the end", registerNamed("torture.a", 4, 4, over, 1));
    EngFieldDesc wrap[] = {{"a", ENG_FIELD_F32, 0xfffffffcu, 2, 0}};
    said("offset wraps", registerNamed("torture.b", 8, 4, wrap, 1));
    EngFieldDesc many[] = {{"a", ENG_FIELD_F32, 0, 0x40000001u, 0}};
    said("count wraps", registerNamed("torture.c", 8, 4, many, 1));
    EngFieldDesc odd[] = {{"a", ENG_FIELD_F64, 1, 0, 0}};
    said("misaligned", registerNamed("torture.d", 16, 8, odd, 1));
    EngFieldDesc twice[] = {{"a", ENG_FIELD_F32, 0, 0, 0}, {"a", ENG_FIELD_F32, 0, 0, 0}};
    said("same field twice", registerNamed("torture.e", 8, 4, twice, 2));
    EngFieldDesc nameless[] = {{nullptr, ENG_FIELD_F32, 0, 0, 0}};
    said("field with no name", registerNamed("torture.f", 4, 4, nameless, 1));
    EngFieldDesc type[] = {{"a", 4000, 0, 0, 0}};
    said("field type", registerNamed("torture.g", 4, 4, type, 1));
    said("null fields", registerNamed("torture.h", 4, 4, nullptr, 1000));
    for (uint32_t al : {0u, 3u, 64u, 4096u, 0x80000000u}) said("align", registerNamed(("torture.al" + std::to_string(al)).c_str(), 16, al, nullptr, 0));
    for (uint32_t sz : {0u, 16777217u, 0xffffffffu}) said("size", registerNamed(("torture.sz" + std::to_string(sz)).c_str(), sz, 4, nullptr, 0));
    said("no name", registerNamed(nullptr, 4, 4, nullptr, 0)); said("empty name", registerNamed("", 4, 4, nullptr, 0));
    said("core name", registerNamed("core.Transform", 4, 4, nullptr, 0)); said("dots", registerNamed("a..b.", 4, 4, nullptr, 0));
    said("long name", registerNamed(std::string(1 << 20, 'x').c_str(), 4, 4, nullptr, 0));
    said("not utf8", registerNamed("torture.\xff\xfe", 4, 4, nullptr, 0));
}},
CASE(args_names) {
    EngEntity e = 0;
    for (const char* n : {"", "::", "a::b", "*", "flecs", "flecs::core", "$x", "(a, b)", "#1", "12345", "\xff\xfe", "\n", "World"}) {
        said("create", engCreateEntity(W, n, &e)); said("rename", engSetEntityName(W, e, n)); engFindEntity(W, n);
    }
    const std::string big(4 << 20, 'n');
    said("big", engCreateEntity(W, big.c_str(), &e)); said("bigrename", engSetEntityName(W, e, big.c_str()));
    char buf[4]; uint32_t len = 0; said("cut", engGetEntityName(W, e, buf, 4, &len)); said("cap0", engGetEntityName(W, e, buf, 0, &len));
}},
CASE(args_numbers) {
    const EngEntity e = makeEntity(); const EngComponent tr = engFindComponent(W, "core.Transform");
    for (float f : {kNan, kInf, -kInf, 3e38f, 1e30f}) {
        EngTransform t = {{f, f, f}, {f, f, f, f}, {f, f, f}};
        said("transform", engAddComponent(W, e, tr, &t, sizeof t)); said("settransform", engSetComponent(W, e, tr, &t, sizeof t));
        EngRay r = {{f, f, f}, {f, f, f}, f}; EngRayHit h; said("ray", engRaycast(W, &r, 1, &h));
        said("move", engMoveCharacter(W, e, f, f)); said("jump", engJumpCharacter(W, e, f));
        said("line", engDrawLine(W, {f, f, f}, {f, f, f}, {f, f, f})); said("sphere", engDrawSphere(W, {f, f, f}, f, {f, f, f}));
        EngVec3 p[4]; uint32_t n = 0; said("path", engNavFindPath(W, {f, f, f}, {f, f, f}, p, 4, &n));
        said("sound", engPlaySoundAt(W, "x.wav", {f, f, f}, nullptr)); said("stepdelta", engStepWithDelta(E, f, nullptr));
        said("cap", engSetFrameCap(E, f, f)); said("anim", engPlayAnimation(W, e, "x", f));
    }
    said("negative step", engStepWithDelta(E, -1, nullptr)); said("huge step", engStepWithDelta(E, 1e300, nullptr));
    step(5);
}},
CASE(args_body_numbers) {
    const EngComponent tr = engFindComponent(W, "core.Transform"), rb = engFindComponent(W, "core.RigidBody");
    for (float f : {kNan, kInf, 3e38f, -5.0f, 0.0f}) {
        const EngEntity e = makeEntity(); EngTransform t = {{0, 1, 0}, {0, 0, 0, 1}, {f, f, f}};
        said("add transform", engAddComponent(W, e, tr, &t, sizeof t));
        std::vector<float> bytes(256, f); if (rb) said("add body", engAddComponent(W, e, rb, bytes.data(), sizeof(EngRigidBody)));
        step(3);
        t.position = {f, f, f}; said("set transform", engSetComponent(W, e, tr, &t, sizeof t)); step(3);
    }
}},
CASE(args_raycast_count) {
    EngRay r = {{0, 5, 0}, {0, -1, 0}, 10}; EngRayHit h;
    said("zero", engRaycast(W, &r, 0, &h)); said("null with zero", engRaycast(W, nullptr, 0, nullptr));
}},
CASE(args_second_engine_and_world) {
    EngWorldDesc wd = ENG_INIT(EngWorldDesc); EngWorld* w2 = nullptr; said("world", engCreateWorld(E, &wd, &w2));
    EngEngineDesc d = ENG_INIT(EngEngineDesc); d.api_version = ENG_API_VERSION; EngEngine* e2 = nullptr;
    said("engine", engCreateEngine(&d, &e2));
    if (e2) { said("world of 2", engCreateWorld(e2, &wd, &w2)); said("step 2", engStepWithDelta(e2, 1.0 / 60, nullptr)); engDestroyEngine(e2); }
}},
// ── Handles ──
CASE(handles_stale_entity) {
    const EngEntity e = makeEntity(); engDestroyEntity(W, e); engDestroyEntity(W, e); float v = 1;
    said("add", engAddComponent(W, e, C, &v, sizeof v)); said("remove", engRemoveComponent(W, e, C)); said("get", engGetComponent(W, e, C, &v, 4));
    said("set", engSetComponent(W, e, C, &v, 4)); said("clone", engCloneEntity(W, e, "x", nullptr)); said("name", engSetEntityName(W, e, "x"));
    said("parent", engSetEntityParent(W, e, makeEntity())); said("parent of", engSetEntityParent(W, makeEntity(), e));
    said("anim", engPlayAnimation(W, e, "x", 0)); said("move", engMoveCharacter(W, e, 1, 1)); uint64_t id[2]; said("stable", engGetEntityStableId(W, e, id));
}},
CASE(handles_junk_entity) {
    for (EngEntity e : {EngEntity(1), EngEntity(2), EngEntity(5), EngEntity(300), EngEntity(600), EngEntity(~0ull), EngEntity(1ull << 63), EngEntity(0xdeadbeefcafe)}) {
        float v = 1; engDestroyEntity(W, e); said("add", engAddComponent(W, e, C, &v, sizeof v)); said("get", engGetComponent(W, e, C, &v, 4));
        said("name", engSetEntityName(W, e, "junk")); said("parent", engSetEntityParent(W, WITNESS, e)); EngEntity o; said("clone", engCloneEntity(W, e, nullptr, &o));
        said("remove", engRemoveComponent(W, e, C));
    }
    engSetEntityParent(W, WITNESS, 0);
}},
CASE(handles_component_as_entity) {
    float v = 1; EngEntity o;
    for (EngEntity e : {EngEntity(C), EngEntity(B)}) {
        said("add", engAddComponent(W, e, C, &v, sizeof v)); said("clone", engCloneEntity(W, e, nullptr, &o)); said("name", engSetEntityName(W, e, "mine")); engDestroyEntity(W, e);
    }
    engDestroyEntity(W, engFindComponent(W, "core.Transform")); makeEntity();
}},
CASE(handles_entity_as_component) {
    const EngEntity e = makeEntity(); char buf[64];
    for (EngComponent c : {EngComponent(e), EngComponent(1), EngComponent(7), EngComponent(400), EngComponent(0xffffffffu), EngComponent(0)}) {
        said("add", engAddComponent(W, e, c, nullptr, 0)); said("get", engGetComponent(W, e, c, buf, 64)); said("set", engSetComponent(W, e, c, buf, 64));
        said("remove", engRemoveComponent(W, e, c)); engHasComponent(W, e, c); EngChangeStream s; said("sub", engSubscribeChanges(W, c, &s));
        EngQueryTerm t[] = {{c, ENG_ACCESS_WRITE, 4, 0}}; EngQueryDesc q = ENG_INIT(EngQueryDesc); q.term_count = 1; q.terms = t; EngQuery qo; said("query", engCreateQuery(W, &q, &qo));
    }
}},
CASE(handles_junk_query_system_stream) {
    for (uint32_t h : {0u, 1u, 99999u, 0xffffffffu}) {
        EngQueryIter* it = nullptr; said("begin", engQueryBegin(W, h, &it)); engDestroyQuery(W, h); engDestroySystem(W, h);
        EngChange c[4]; uint32_t n = 4; said("read", engReadChanges(W, h, c, &n)); engUnsubscribeChanges(W, h);
    }
}},
CASE(handles_double_destroy) {
    const EngQuery q = makeQuery(ENG_ACCESS_READ); engDestroyQuery(W, q); engDestroyQuery(W, q);
    EngSystem s = makeSystem("torture.dd", [](const EngSystemContext*, const EngQueryBatch*) {}); engDestroySystem(W, s); engDestroySystem(W, s);
    EngChangeStream st; engSubscribeChanges(W, C, &st); engUnsubscribeChanges(W, st); engUnsubscribeChanges(W, st);
    EngQueryIter* it = nullptr; said("begin destroyed", engQueryBegin(W, q, &it));
}},
CASE(handles_parent_cycle_and_depth) {
    EngEntity a = makeEntity(), b = makeEntity(); said("self", engSetEntityParent(W, a, a)); said("ab", engSetEntityParent(W, a, b)); said("ba", engSetEntityParent(W, b, a));
    EngEntity top = makeEntity(); EngResult r = ENG_OK;
    for (int i = 0; i < 5000; ++i) { EngEntity e = makeEntity(); r = engSetEntityParent(W, e, top); top = e; }
    said("last of 5000", r); step(2);
}},
// ── Memory ──
CASE(memory_blob_lifetime) {
    EngBlob b = 0; char data[16] = "hello"; said("make", engCreateBlob(W, data, 16, &b));
    const EngEntity e = makeEntity(); said("hold", engAddComponent(W, e, B, &b, sizeof b)); engDestroyEntity(W, e);
    const void* p; uint32_t n; said("get freed", engGetBlob(W, b, &p, &n)); said("set freed", engSetBlob(W, b, data, 16));
    const EngEntity e2 = makeEntity(); said("hold freed", engAddComponent(W, e2, B, &b, sizeof b));
}},
CASE(memory_blob_junk) {
    for (EngBlob b : {EngBlob(1), EngBlob(99), EngBlob(~0ull), EngBlob(0xdeadbeef00000001ull)}) {
        const void* p; uint32_t n; said("get", engGetBlob(W, b, &p, &n)); said("set", engSetBlob(W, b, "x", 1));
        const EngEntity e = makeEntity(); said("hold", engAddComponent(W, e, B, &b, sizeof b)); EngBlob o = 7; said("read back", engGetComponent(W, e, B, &o, sizeof o)); engDestroyEntity(W, e);
    }
}},
CASE(memory_blob_junk_in_column) {
    for (int i = 0; i < 8; ++i) engAddComponent(W, makeEntity(), B, nullptr, 0);
    EngQueryTerm t[] = {{B, ENG_ACCESS_WRITE, 8, 0}}; EngQueryDesc d = ENG_INIT(EngQueryDesc); d.term_count = 1; d.terms = t;
    EngQuery q = 0; engCreateQuery(W, &d, &q); EngQueryIter* it = nullptr; engQueryBegin(W, q, &it);
    EngQueryBatch b = ENG_INIT(EngQueryBatch);
    while (engQueryNext(it, &b)) for (uint32_t i = 0; i < b.count; ++i) static_cast<EngBlob*>(b.columns[0])[i] = 0xdeadbeef00000000ull + i;
    engQueryEnd(it); step(3);
}},
CASE(memory_blob_same_in_many) {
    EngBlob b = 0; engCreateBlob(W, "shared", 6, &b); std::vector<EngEntity> es;
    for (int i = 0; i < 50; ++i) { es.push_back(makeEntity()); engAddComponent(W, es.back(), B, &b, sizeof b); }
    for (EngEntity e : es) { EngBlob h = 0; engGetComponent(W, e, B, &h, sizeof h); const void* p; uint32_t n = 0; if (engGetBlob(W, h, &p, &n) != ENG_OK || n != 6) said("LOST", -99); engDestroyEntity(W, e); }
}},
CASE(memory_blob_set_from_itself) {
    EngBlob b = 0; std::vector<char> big(1 << 20, 'x'); engCreateBlob(W, big.data(), (uint32_t)big.size(), &b);
    const void* p; uint32_t n; engGetBlob(W, b, &p, &n); said("from itself", engSetBlob(W, b, p, n));
    engGetBlob(W, b, &p, &n); said("from its middle", engSetBlob(W, b, static_cast<const char*>(p) + n / 2, n / 2));
}},
CASE(memory_blob_sizes) {
    EngBlob b = 0; static char one[1]; said("zero", engCreateBlob(W, nullptr, 0, &b));
    for (uint32_t s : {16777217u, 0x7fffffffu, 0xffffffffu}) { said("huge", engCreateBlob(W, one, s, &b)); said("huge null", engCreateBlob(W, nullptr, s, &b)); said("set huge", engSetBlob(W, b, one, s)); }
}},
CASE(memory_component_set_from_engine_memory) {
    // The engine's own column, given back to it while it moves.
    const EngQuery q = makeQuery(ENG_ACCESS_WRITE); EngQueryIter* it = nullptr; engQueryBegin(W, q, &it); EngQueryBatch b = ENG_INIT(EngQueryBatch);
    while (engQueryNext(it, &b)) for (uint32_t i = 0; i < b.count; ++i) said("set", engSetComponent(W, b.entities[i], C, static_cast<float*>(b.columns[0]) + i, 4));
    engQueryEnd(it);
}},
CASE(memory_wrong_sizes) {
    const EngEntity e = makeEntity(); char buf[64] = {};
    for (uint32_t s : {0u, 1u, 3u, 5u, 64u, 0xffffffffu}) { said("get", engGetComponent(W, e, C, buf, s)); said("set", engSetComponent(W, e, C, buf, s)); }
}},
CASE(memory_desc_freed_after_register) {
    char* name = dupText("torture.Freed"); char* fname = dupText("field");
    auto* f = new EngFieldDesc[1]{{fname, ENG_FIELD_F32, 0, 0, 0}}; float* def = new float(7);
    EngComponentDesc d = ENG_INIT(EngComponentDesc); d.name = name; d.size = 4; d.align = 4; d.fields = f; d.field_count = 1; d.defaults = def;
    EngComponent c = 0; said("register", engRegisterComponent(W, &d, &c)); std::memset(name, 'z', 13); std::free(name); std::free(fname); delete[] f; delete def;
    const EngEntity e = makeEntity(); said("add", engAddComponent(W, e, c, nullptr, 0)); float v = 0; said("get", engGetComponent(W, e, c, &v, 4));
    said(v == 7 ? "default kept" : "DEFAULT LOST", v == 7 ? 0 : -99); engFindComponent(W, "torture.Freed");
}},
CASE(memory_system_desc_freed) {
    char* name = dupText("torture.sysfreed"); char* after = dupText("torture.other"); const char** list = new const char*[1]{after};
    EngSystemDesc d = ENG_INIT(EngSystemDesc); d.name = name; d.run_after = list; d.run_after_count = 1; d.fn = [](const EngSystemContext*, const EngQueryBatch*) {};
    EngSystem s; said("create", engCreateSystem(W, &d, &s)); std::memset(name, 'z', 16); std::free(name); std::free(after); delete[] list;
    makeSystem("torture.other", [](const EngSystemContext*, const EngQueryBatch*) {}); step(2);
}},
CASE(memory_query_terms_freed) {
    auto* t = new EngQueryTerm[1]{{C, ENG_ACCESS_READ, 4, 0}}; EngQueryDesc d = ENG_INIT(EngQueryDesc); d.term_count = 1; d.terms = t; EngQuery q;
    said("create", engCreateQuery(W, &d, &q)); delete[] t; EngQueryIter* it = nullptr; said("begin", engQueryBegin(W, q, &it)); EngQueryBatch b = ENG_INIT(EngQueryBatch); while (engQueryNext(it, &b)) {} engQueryEnd(it);
}},
CASE(memory_error_message_kept) {
    float v; engGetComponent(W, 999999, C, &v, 4); const char* m = engGetLastErrorMessage();
    for (int i = 0; i < 1000; ++i) { engGetComponent(W, 999999, 12345, &v, 4); engFindComponent(W, std::string(1000 + i, 'q').c_str()); }
    (void)m; std::printf("MSG %zu\n", std::strlen(engGetLastErrorMessage()));
}},
CASE(memory_many_components) { for (int i = 0; i < 2000; ++i) { const auto n = "torture.many" + std::to_string(i); if (registerNamed(n.c_str(), 64, 8, nullptr, 0) != ENG_OK) { said(n.c_str(), -1); break; } } makeEntity(); step(2); }},
CASE(memory_many_queries) { EngQuery q = 0; for (int i = 0; i < 20000; ++i) q = makeQuery(ENG_ACCESS_READ); said("last", q ? 0 : -1); step(2); }},
CASE(memory_many_systems) { for (int i = 0; i < 2000; ++i) { const auto n = "torture.sys" + std::to_string(i); EngSystemDesc d = ENG_INIT(EngSystemDesc); d.name = n.c_str(); d.fn = [](const EngSystemContext*, const EngQueryBatch*) {}; EngSystem s; engCreateSystem(W, &d, &s); } step(2); }},
// ── Query iteration ──
CASE(iter_destroy_during) {
    for (int i = 0; i < 100; ++i) makeEntity();
    const EngQuery q = makeQuery(ENG_ACCESS_WRITE); EngQueryIter* it = nullptr; engQueryBegin(W, q, &it); EngQueryBatch b = ENG_INIT(EngQueryBatch);
    while (engQueryNext(it, &b)) for (uint32_t i = 0; i < b.count; ++i) if (b.entities[i] != WITNESS) { engDestroyEntity(W, b.entities[i]); engRemoveComponent(W, b.entities[i], C); engAddComponent(W, b.entities[i], B, nullptr, 0); makeEntity(); static_cast<float*>(b.columns[0])[i] = 1; }
    engDestroyQuery(W, q); engDestroyWorld(W); engQueryEnd(it);
}},
CASE(iter_never_ended) { EngQueryIter* it = nullptr; engQueryBegin(W, makeQuery(ENG_ACCESS_READ), &it); said("step", engStepWithDelta(E, 1.0 / 60, nullptr)); engQueryEnd(it); }},
CASE(iter_ended_twice) { EngQueryIter* it = nullptr; engQueryBegin(W, makeQuery(ENG_ACCESS_READ), &it); engQueryEnd(it); engQueryEnd(it); }},
CASE(iter_next_after_end) { EngQueryIter* it = nullptr; engQueryBegin(W, makeQuery(ENG_ACCESS_READ), &it); engQueryEnd(it); EngQueryBatch b = ENG_INIT(EngQueryBatch); engQueryNext(it, &b); }},
CASE(iter_next_after_finished) { EngQueryIter* it = nullptr; engQueryBegin(W, makeQuery(ENG_ACCESS_READ), &it); EngQueryBatch b = ENG_INIT(EngQueryBatch); while (engQueryNext(it, &b)) {} engQueryNext(it, &b); engQueryNext(it, &b); engMarkChanged(it, 0, 0, 5); engQueryEnd(it); }},
CASE(iter_nested_same) {
    const EngQuery q = makeQuery(ENG_ACCESS_WRITE); EngQueryIter *a = nullptr, *c = nullptr; said("outer", engQueryBegin(W, q, &a)); said("inner", engQueryBegin(W, q, &c));
    EngQueryBatch b = ENG_INIT(EngQueryBatch); if (a) engQueryNext(a, &b); if (c) engQueryNext(c, &b); if (a) engQueryEnd(a); if (c) engQueryEnd(c);
}},
CASE(iter_mark_out_of_range) {
    const EngQuery q = makeQuery(ENG_ACCESS_WRITE_MARKED); EngChangeStream s; engSubscribeChanges(W, C, &s); EngQueryIter* it = nullptr; engQueryBegin(W, q, &it); EngQueryBatch b = ENG_INIT(EngQueryBatch);
    engMarkChanged(it, 0, 0, 1); while (engQueryNext(it, &b)) { engMarkChanged(it, 0, b.count, 1); engMarkChanged(it, 0, 0xffffffffu, 2); engMarkChanged(it, 0, 0, 0xffffffffu); engMarkChanged(it, 99, 0, 1); }
    engQueryEnd(it); EngChange c[8]; uint32_t n = 8; said("read", engReadChanges(W, s, c, &n));
}},
CASE(iter_leaked_by_system) {
    static EngQuery q; q = makeQuery(ENG_ACCESS_READ);
    makeSystem("torture.leak", [](const EngSystemContext*, const EngQueryBatch*) { EngQueryIter* it = nullptr; engQueryBegin(W, q, &it); }); step(5);
}},
CASE(iter_context_iter_ended_by_system) {
    makeSystem("torture.endctx", [](const EngSystemContext* c, const EngQueryBatch*) { engQueryEnd(c->iter); }, nullptr, makeQuery(ENG_ACCESS_READ)); step(5);
}},
CASE(iter_context_kept) {
    static EngQueryIter* kept; static const EngQueryBatch* batch; static EngSystemContext copy;
    makeSystem("torture.keep", [](const EngSystemContext* c, const EngQueryBatch* b) { kept = c->iter; batch = b; copy = *c; }, nullptr, makeQuery(ENG_ACCESS_WRITE_MARKED)); step(2);
    (void)batch; EngQueryBatch b = ENG_INIT(EngQueryBatch); engMarkChanged(kept, 0, 0, 1); engQueryNext(kept, &b); engQueryEnd(kept); step(2);
}},
// ── Callbacks ──
CASE(callback_destroys_everything) {
    makeSystem("torture.wreck", [](const EngSystemContext* c, const EngQueryBatch*) { engDestroyWorld(c->world); engDestroyEngine(E); engDestroyEntity(W, c->world ? makeEntity() : 0); engStepWithDelta(E, 1, nullptr); EngWorldDesc d = ENG_INIT(EngWorldDesc); EngWorld* w; engCreateWorld(E, &d, &w); }); step(5);
}},
CASE(callback_creates_and_destroys_systems) {
    static int n; makeSystem("torture.breed", [](const EngSystemContext*, const EngQueryBatch*) { const auto name = "torture.child" + std::to_string(n++); EngSystemDesc d = ENG_INIT(EngSystemDesc); d.name = name.c_str(); d.fn = [](const EngSystemContext*, const EngQueryBatch*) {}; EngSystem s; engCreateSystem(W, &d, &s); if (n % 2) engDestroySystem(W, s); }); step(60);
}},
CASE(callback_destroys_itself_and_query) {
    static EngSystem self; static EngQuery q; q = makeQuery(ENG_ACCESS_WRITE);
    self = makeSystem("torture.self", [](const EngSystemContext*, const EngQueryBatch*) { engDestroySystem(W, self); engDestroyQuery(W, q); }, nullptr, q); step(5);
}},
CASE(callback_registers_components) {
    static int n; makeSystem("torture.reg", [](const EngSystemContext*, const EngQueryBatch*) { if (n++ < 50) said("reg", registerNamed(("torture.dyn" + std::to_string(n)).c_str(), 8, 8, nullptr, 0)); EngChangeStream s; engSubscribeChanges(W, C, &s); makeEntity(); }, nullptr, makeQuery(ENG_ACCESS_READ)); step(10);
}},
CASE(callback_throws) { makeSystem("torture.throw", [](const EngSystemContext*, const EngQueryBatch*) { throw std::runtime_error("from a system"); }); step(5); }},
CASE(callback_throws_with_query) { makeSystem("torture.throwq", [](const EngSystemContext*, const EngQueryBatch*) { throw 42; }, nullptr, makeQuery(ENG_ACCESS_WRITE)); step(5); }},
CASE(callback_throw_caught_by_program) {
    makeSystem("torture.throwc", [](const EngSystemContext*, const EngQueryBatch*) { throw 42; }, nullptr, makeQuery(ENG_ACCESS_WRITE));
    for (int i = 0; i < 5; ++i) { try { step(1); } catch (...) { std::printf("CAUGHT\n"); } }
}},
CASE(callback_quit_and_run) { makeSystem("torture.quit", [](const EngSystemContext*, const EngQueryBatch*) { engRequestQuit(E); engRun(E, nullptr, nullptr); }); step(3); }},
CASE(callback_log_flood) { makeSystem("torture.log", [](const EngSystemContext*, const EngQueryBatch*) { for (int i = 0; i < 500; ++i) engLog(ENG_LOG_INFO, "%s%n", "%s%s%s%n %x"); }); step(5); const std::string big(1 << 20, '%'); engLog(ENG_LOG_ERROR, big.c_str(), big.c_str()); engLog(12345, "x", "y"); }},
// ── Modules ──
CASE(module_bad_descriptions) {
    EngModuleDesc m{}; const EngModuleDesc* list[] = {&m, nullptr, &m};
    EngEngineDesc d = ENG_INIT(EngEngineDesc); d.api_version = ENG_API_VERSION; d.modules = list; d.module_count = 3; EngEngine* e = nullptr;
    said("zeroed", engCreateEngine(&d, &e)); m.struct_size = sizeof m; m.api_version = ENG_API_VERSION; m.name = "m"; d.module_count = 2; said("null entry", engCreateEngine(&d, &e));
    list[1] = &m; said("twice", engCreateEngine(&d, &e)); d.module_count = 1; m.api_version = 0xffffffffu; said("future", engCreateEngine(&d, &e));
    m.api_version = ENG_API_VERSION; m.requires_service_count = 9; said("services", engCreateEngine(&d, &e)); d.modules = nullptr; d.module_count = 5; said("null list", engCreateEngine(&d, &e));
}},
CASE(module_callbacks_misbehave) {
    static EngModuleDesc m{}; m.struct_size = sizeof m; m.api_version = ENG_API_VERSION; m.name = "bad";
    m.on_load = [](EngEngine* e, void** s) -> EngResult { *s = junkPtr<void>(0x1234); engDestroyEngine(e); engStepWithDelta(e, 1, nullptr); return 12345; };
    m.on_unload = [](EngEngine* e, void*) { engDestroyEngine(e); engStep(e, nullptr); };
    m.on_world_start = [](EngWorld* w, void*, void**) -> EngResult { engDestroyWorld(w); return ENG_OK; }; m.on_world_stop = [](EngWorld* w, void*, void*) { engDestroyWorld(w); EngEntity e; engCreateEntity(w, "late", &e); };
    static const EngModuleDesc* list[] = {&m}; EngEngineDesc d = ENG_INIT(EngEngineDesc); d.api_version = ENG_API_VERSION; d.modules = list; d.module_count = 1; EngEngine* e = nullptr;
    said("positive result", engCreateEngine(&d, &e)); if (e) engDestroyEngine(e);
    m.on_load = nullptr; e = nullptr; said("engine", engCreateEngine(&d, &e)); if (e) { EngWorldDesc wd = ENG_INIT(EngWorldDesc); EngWorld* w = nullptr; said("world", engCreateWorld(e, &wd, &w)); engDestroyEngine(e); }
}},
// ── Threads ──
CASE(threads_error_messages) { onThreads(false, [](int t) { float v; engGetComponent(nullptr, t, C, &v, 4); (void)std::strlen(engGetLastErrorMessage()); engGetApiVersion(); }); }},
CASE(threads_log) { onThreads(true, [](int) { engLog(ENG_LOG_DEBUG, "Torture", "from a thread"); }); }},
CASE(threads_create_entities) { onThreads(true, [](int) { EngEntity e = 0; engCreateEntity(W, nullptr, &e); engAddComponent(W, e, C, nullptr, 0); engDestroyEntity(W, e); }); }},
CASE(threads_set_components) { onThreads(true, [](int t) { float v = (float)t; engSetComponent(W, WITNESS, C, &v, 4); }); }},
CASE(threads_read_components) { onThreads(true, [](int) { float v; engGetComponent(W, WITNESS, C, &v, 4); engIsEntityAlive(W, WITNESS); engHasComponent(W, WITNESS, C); }); }},
CASE(threads_register) { onThreads(true, [](int t) { static thread_local int n = 0; if (n < 50) registerNamed(("torture.t" + std::to_string(t) + "_" + std::to_string(n++)).c_str(), 8, 8, nullptr, 0); }); }},
CASE(threads_queries) { onThreads(true, [](int) { const EngQuery q = makeQuery(ENG_ACCESS_READ); EngQueryIter* it = nullptr; if (engQueryBegin(W, q, &it) == ENG_OK) { EngQueryBatch b = ENG_INIT(EngQueryBatch); while (engQueryNext(it, &b)) {} engQueryEnd(it); } engDestroyQuery(W, q); }); }},
CASE(threads_blobs) { onThreads(true, [](int) { EngBlob b = 0; engCreateBlob(W, "abc", 3, &b); const void* p; uint32_t n; engGetBlob(W, b, &p, &n); engSetBlob(W, b, "defg", 4); }); }},
CASE(threads_changes) { onThreads(true, [](int) { EngChangeStream s = 0; engSubscribeChanges(W, C, &s); EngChange c[8]; uint32_t n = 8; engReadChanges(W, s, c, &n); engUnsubscribeChanges(W, s); }); }},
CASE(threads_systems) { onThreads(true, [](int t) { static thread_local int n = 0; EngSystemDesc d = ENG_INIT(EngSystemDesc); const auto name = "torture.ts" + std::to_string(t) + "_" + std::to_string(n++); d.name = name.c_str(); d.fn = [](const EngSystemContext*, const EngQueryBatch*) {}; EngSystem s = 0; engCreateSystem(W, &d, &s); engDestroySystem(W, s); }); }},
CASE(threads_step) { onThreads(true, [](int) { engStepWithDelta(E, 1.0 / 60, nullptr); }); }},
CASE(threads_raycast_and_draw) { onThreads(true, [](int) { EngRay r = {{0, 5, 0}, {0, -1, 0}, 10}; EngRayHit h; engRaycast(W, &r, 1, &h); engDrawLine(W, {}, {1, 1, 1}, {1, 0, 0}); const EngContact* c; uint32_t n; engGetContacts(W, &c, &n); }); }},
CASE(threads_input_and_sound) { onThreads(true, [](int) { EngActionState a = ENG_INIT(EngActionState); engGetActionState(W, "Jump", &a); float x, y; engReadLookDelta(W, &x, &y); engPlaySound(W, "x.wav", nullptr); engSetFrameCap(E, 60, 30); engSetFrameCap(E, 0, 0); }); }},
CASE(threads_destroy_world) { std::thread t([] { engDestroyWorld(W); }); step(5); t.join(); }},
CASE(threads_destroy_engine) { std::thread t([] { engDestroyEngine(E); }); t.join(); std::printf("MSG %s\n", engGetLastErrorMessage()); }},
CASE(threads_still_running_at_exit) { static std::atomic<bool> go{true}; std::thread([] { while (go) { engLog(ENG_LOG_DEBUG, "Torture", "still here"); std::this_thread::sleep_for(std::chrono::milliseconds(1)); } }).detach(); }},
CASE(threads_second_engine_on_another) { std::thread t([] { EngEngineDesc d = ENG_INIT(EngEngineDesc); d.api_version = ENG_API_VERSION; EngEngine* e = nullptr; said("engine", engCreateEngine(&d, &e)); if (e) engDestroyEngine(e); }); t.join(); }},
// ── After the end ──
CASE(after_world_destroyed) {
    engDestroyWorld(W); EngEntity e = 0; float v = 0; said("create", engCreateEntity(W, "x", &e)); said("get", engGetComponent(W, WITNESS, C, &v, 4)); EngQueryTerm t[] = {{C, ENG_ACCESS_READ, 4, 0}}; EngQueryDesc q = ENG_INIT(EngQueryDesc); q.term_count = 1; q.terms = t; EngQuery qo; said("query", engCreateQuery(W, &q, &qo)); engDestroyWorld(W); step(2);
}},
CASE(after_engine_destroyed) { engDestroyEngine(E); said("step", engStepWithDelta(E, 1, nullptr)); EngEntity e; said("create", engCreateEntity(W, "x", &e)); engDestroyWorld(W); engDestroyEngine(E); }},
CASE(handles_world_is_junk) { EngEntity e; said("create", engCreateEntity(junkPtr<EngWorld>(0x1234), "x", &e)); }},
CASE(handles_engine_is_junk) { static char junk[4096]; std::memset(junk, 0xab, sizeof junk); said("step", engStepWithDelta(reinterpret_cast<EngEngine*>(junk), 1, nullptr)); }},
CASE(handles_world_is_engine) { EngEntity e; said("create", engCreateEntity(reinterpret_cast<EngWorld*>(E), "x", &e)); }},
// ── Wild: what nothing in this process can stop ──
CASE(wild_free_engine) { std::free(E); }},
CASE(wild_free_world) { std::free(W); }},
CASE(wild_free_blob_bytes) { EngBlob b; engCreateBlob(W, "abc", 3, &b); const void* p; uint32_t n; engGetBlob(W, b, &p, &n); std::free(const_cast<void*>(p)); }},
CASE(wild_free_error_message) { float v; engGetComponent(W, 99, C, &v, 4); std::free(const_cast<char*>(engGetLastErrorMessage())); }},
CASE(wild_free_column) { EngQueryIter* it; engQueryBegin(W, makeQuery(ENG_ACCESS_WRITE), &it); EngQueryBatch b = ENG_INIT(EngQueryBatch); engQueryNext(it, &b); std::free(b.columns[0]); engQueryEnd(it); }},
CASE(wild_write_blob_bytes) { EngBlob b; engCreateBlob(W, "abc", 3, &b); const void* p; uint32_t n; engGetBlob(W, b, &p, &n); std::memset(const_cast<void*>(p), 0x41, 4096); }},
CASE(wild_write_past_column) { EngQueryIter* it; engQueryBegin(W, makeQuery(ENG_ACCESS_WRITE), &it); EngQueryBatch b = ENG_INIT(EngQueryBatch); engQueryNext(it, &b); std::memset(b.columns[0], 0x41, 1 << 16); engQueryEnd(it); step(5); }},
CASE(wild_keep_column) { EngQueryIter* it; engQueryBegin(W, makeQuery(ENG_ACCESS_WRITE), &it); EngQueryBatch b = ENG_INIT(EngQueryBatch); engQueryNext(it, &b); auto* p = static_cast<float*>(b.columns[0]); engQueryEnd(it); for (int i = 0; i < 5000; ++i) makeEntity(); *p = 5; }},
CASE(wild_write_null) { *junkPtr<volatile int>(8) = 1; }},
CASE(wild_abort) { std::abort(); }},
CASE(wild_exit) { std::exit(0); }},
CASE(wild_terminate_thread) { std::thread([] { throw 1; }).join(); }},
CASE(wild_stack_overflow) { static std::function<int(int)> f = [](int n) { volatile char pad[4096]; pad[0] = (char)n; return f(n + 1) + pad[0]; }; f(0); }},
CASE(wild_endless_loop) { for (volatile int i = 0;; i = i + 1) {} }},
};

} // namespace

int main(int argc, char** argv) {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    if (argc > 1 && std::string(argv[1]) == "--list") { for (const Case& c : kCases) std::printf("%s\n", c.name); return 0; }
    const Case* run = nullptr;
    for (const Case& c : kCases) if (argc > 1 && std::string(argv[1]) == c.name) run = &c;
    if (!run) { std::fprintf(stderr, "usage: native_torture_host --list | <case>\n"); return 2; }

    EngEngineDesc d = ENG_INIT(EngEngineDesc);
    d.api_version = ENG_API_VERSION; d.app_name = "native_torture"; d.pacing = ENG_PACING_HOST;
    EngWorldDesc wd = ENG_INIT(EngWorldDesc);
    if (engCreateEngine(&d, &E) != ENG_OK || engCreateWorld(E, &wd, &W) != ENG_OK) { std::printf("HOST no engine: %s\n", engGetLastErrorMessage()); return 2; }
    EngFieldDesc fv[] = {{"v", ENG_FIELD_F32, 0, 0, 0}}, fb[] = {{"b", ENG_FIELD_BLOB, 0, 0, 0}};
    EngComponentDesc cd = ENG_INIT(EngComponentDesc);
    cd.name = "torture.Value"; cd.size = 4; cd.align = 4; cd.fields = fv; cd.field_count = 1; engRegisterComponent(W, &cd, &C);
    cd.name = "torture.Blob"; cd.size = 8; cd.align = 8; cd.fields = fb; engRegisterComponent(W, &cd, &B);
    engCreateEntity(W, "witness", &WITNESS); engAddComponent(W, WITNESS, C, nullptr, 0);
    EngSystemDesc sd = ENG_INIT(EngSystemDesc); sd.name = "torture.witness"; sd.phase = ENG_PHASE_FIXED_UPDATE;
    sd.fn = [](const EngSystemContext*, const EngQueryBatch*) { ++g_witness; };
    EngSystem s; engCreateSystem(W, &sd, &s);
    step(10);
    std::printf("HOST witness before %d\n", g_witness.load());
    run->run();
    std::printf("HOST case done\n");
    g_witness = 0;
    const std::string n = run->name;
    if (n != "after_engine_destroyed") {
        step(60);
        std::printf("HOST witness after %d\n", g_witness.load());
        engDestroyEngine(E);
        std::printf("HOST destroyed: %s\n", engGetLastErrorMessage());
    } else std::printf("HOST witness after 60\n");
    std::printf("HOST clean exit %d %d\n", g_ok, g_refused);
    return 0;
}
