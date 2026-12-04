// cpp_module_engine: a kit that uses the engine it was given, and keeps data for
// one world (eng_kit_engine_test, WO-111 step 6). What it saw goes in a
// component on the entity "seen".
#define ENG_CLIENT_IMPLEMENTATION
#include <eng/eng_client.h>
#include <eng/eng.hpp>

struct Seen {
    uint32_t engine = 0;        // the world's engine was given, and is running
    uint32_t steps = 0;         // counted in PerWorld: 0 again in each world
    int32_t step = 9, pump = 9, destroy = 9, create = 9, window = 9, cap = 9, get = 9, quit = 9, end = 9, run = 9;
    uint32_t windows = 9, has_window = 9;
};
ENG_COMPONENT(Seen, "probe.Seen", eng::field("engine", &Seen::engine), eng::field("steps", &Seen::steps),
              eng::field("step", &Seen::step), eng::field("pump", &Seen::pump), eng::field("destroy", &Seen::destroy),
              eng::field("create", &Seen::create), eng::field("window", &Seen::window), eng::field("cap", &Seen::cap),
              eng::field("get", &Seen::get), eng::field("quit", &Seen::quit), eng::field("end", &Seen::end),
              eng::field("run", &Seen::run), eng::field("windows", &Seen::windows), eng::field("has_window", &Seen::has_window))

namespace {
// What only a program may do, tried from everywhere a kit's code runs.
void tryAll(EngWorld* w, EngEngine* e, Seen& s) {
    s.step = engStepWithDelta(e, 1.0 / 60.0, nullptr);
    s.pump = engPumpEvents(e);
    s.run = engRun(e, nullptr, nullptr);
    s.destroy = engDestroyEngine(e);
    EngWorld* second = nullptr;
    s.create = engCreateWorld(e, nullptr, &second);
    EngWindowDesc d = ENG_INIT(EngWindowDesc);
    EngWindow win = 0;
    s.window = engCreateWindow(e, &d, &win);
    s.end = engDestroyWorld(w);
    s.cap = engSetFrameCap(e, 60, 10);
    s.get = engGetPrimaryWindow(e, &win);
    EngWindowCapabilities c = ENG_INIT(EngWindowCapabilities);
    if (engGetWindowCapabilities(e, &c) == ENG_OK) s.windows = c.max_windows;
    s.engine = engIsRunning(e);
}

struct ProbeKit {
    struct PerWorld {
        eng::Component<Seen> comp;
        eng::System system;
        uint32_t steps = 0;
    };
    eng::Result<void> start(eng::World w, PerWorld& data) {
        auto comp = w.component<Seen>();
        if (!comp) return comp.error();
        data.comp = *comp;
        auto engine = w.engine();
        if (!engine) return engine.error();
        Seen s;
        tryAll(w.get(), *engine, s);   // while the engine is still starting
        const EngResult bad[] = {s.step, s.pump, s.run, s.destroy, s.create, s.window, s.end};
        for (EngResult r : bad) if (r != ENG_ERROR_REFUSED) return eng::Error{ENG_ERROR_INTERNAL, "a call was not refused at start"};
        auto e = w.createEntity("seen");
        if (!e || !e->add(data.comp, Seen{})) return eng::Error{ENG_ERROR_INTERNAL, "no entity"};
        eng::SystemOptions o;
        o.name = "probe.tick";
        o.phase = ENG_PHASE_FIXED_UPDATE;
        data.system = eng::System::every(w, o, [&data](const eng::Step& step) {
            eng::World sw = step.world;
            auto found = sw.find("seen");
            auto seen = found.get(data.comp);
            if (!seen) return;
            seen->steps = ++data.steps;
            auto en = sw.engine();
            if (en && data.steps == 1) tryAll(sw.get(), *en, *seen);
            if (en && data.steps == 3) seen->quit = engRequestQuit(*en);
            found.set(data.comp, *seen);
        });
        if (!data.system) return data.system.error();
        return {};
    }
    void stop(eng::World w, PerWorld&) {
        auto en = w.engine();
        Seen s;
        if (en) tryAll(w.get(), *en, s);   // while it ends
    }
};
}  // namespace

ENG_MODULE_EXPORT const EngModuleDesc* engModuleEntry(EngGetProcFn get_proc) {
    if (engClientLoad(get_proc, nullptr) != ENG_OK) return nullptr;
    return eng::module<ProbeKit>("probe", "1.0");
}
