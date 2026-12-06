// ── still_frame_test — a frame is drawn only for a reason ────────────────────
// runtime/still_frame.h decides, each frame of a program's engine, whether the
// frame would show the last picture again; then nothing is drawn or presented
// and the loop waits for input. A title, pause or game-over screen over a still
// world cost 14 % of a core drawing the same picture (Instruments, 2026-12-06).
//
// Missing a reason freezes the screen, so each reason is driven here, and so is
// what is NOT a reason (a component the picture does not show). Pure: a flecs
// world and the change streams, no window, no GPU.
#include <cstdio>
#include <string>

#include <flecs.h>

#include "components/camera.h"
#include "components/change_stream.h"
#include "components/light.h"
#include "components/mesh_renderer.h"
#include "components/name.h"
#include "core/transform.h"
#include "runtime/still_frame.h"

static int g_failures = 0;
#define CHECK(c, ...) do { if(!(c)){std::printf("  FAIL  " __VA_ARGS__);std::printf("\n");++g_failures;} \
                           else {std::printf("  ok    " __VA_ARGS__);std::printf("\n");} } while(0)

namespace {

struct Run {
    flecs::world& w;
    StillFrame s;
    StillFrame::Frame f;
    explicit Run(flecs::world& world) : w(world) { f.width = 1600; f.height = 900; f.now = 10.0; }
    // One frame, 1/60 s after the last: whether it is drawn.
    bool step() { f.now += 1.0 / 60.0; return s.needed(w, f); }
    // Frames until one is still; how many were drawn.
    int settle() { int n = 0; while (step() && n < 20) ++n; return n; }
};

const char* why(const StillFrame& s) { return s.why() ? s.why() : "(still)"; }

}  // namespace

int main() {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    std::printf("still_frame_test\n");
    flecs::world w;
    flecs::entity box = w.entity().set(Transform{}).set(MeshRenderer{});
    flecs::entity cam = w.entity().set(Transform{}).set(Camera{});
    flecs::entity named = w.entity().set(Name{"a name"});
    Run r(w);

    std::printf("-- a new world draws, then goes still --\n");
    CHECK(r.step(), "the first frame is drawn (%s)", why(r.s));
    const int start = 1 + r.settle();
    CHECK(start == 4, "a new world, two more starting frames, and one settling: %d drawn", start);
    CHECK(!r.step() && !r.step() && r.s.why() == nullptr, "then nothing changes and nothing is drawn");

    std::printf("-- each reason draws a frame, and one more so bgfx flips it --\n");
    auto drawsFor = [&](const char* what, auto change) {
        change();
        const bool drawn = r.step();
        const char* reason = why(r.s);
        // These say what happened in one frame: the next frame's are false.
        r.f.uploadDrained = r.f.externalDraws = r.f.wasUnseen = false;
        const bool settled = r.step() && std::string(why(r.s)) == "settling";
        const bool still = !r.step();
        CHECK(drawn && settled && still, "%s: drawn (%s), settled, then still", what, reason);
    };
    drawsFor("a Transform set", [&] { box.set(Transform{{1, 2, 3}}); });
    drawsFor("a Transform written in place and marked", [&] {
        box.get_mut<Transform>().position.x = 5;
        changes::markChanged<Transform>(box);
    });
    drawsFor("a camera changed", [&] { Camera c = cam.get<Camera>(); c.fov = 50; cam.set(c); });
    drawsFor("a light added", [&] { w.entity().set(Transform{}).set(Light{}); });
    drawsFor("a mesh removed", [&] { box.remove<MeshRenderer>(); });
    drawsFor("an entity disabled", [&] { cam.disable(); });
    drawsFor("an entity parented", [&] { box.child_of(cam); });
    drawsFor("the UI built a frame", [&] { ++r.f.uiRevision; });
    drawsFor("a material added", [&] { ++r.f.materialRevision; });
    drawsFor("a mesh loaded", [&] { ++r.f.meshRevision; });
    drawsFor("an upload drained", [&] { r.f.uploadDrained = true; });
    drawsFor("draws submitted from outside the scene", [&] { r.f.externalDraws = true; });
    drawsFor("the window resized", [&] { r.f.width = 1280; });
    drawsFor("the window seen again", [&] { r.f.wasUnseen = true; });

    std::printf("-- what the picture does not show is no reason --\n");
    named.set(Name{"another name"});
    CHECK(!r.step(), "a Name changed: still (%s)", why(r.s));
    box.get_mut<Transform>().position.y = 9;   // written, never marked: the writer's bug
    CHECK(!r.step(), "an unmarked write is not seen (a writer must mark, WO-072): still");

    std::printf("-- a running simulation draws every frame --\n");
    r.f.simStepped = true;
    int drawn = 0;
    for (int i = 0; i < 10; ++i) drawn += r.step() ? 1 : 0;
    CHECK(drawn == 10, "10 of 10 frames drawn while it runs");
    r.f.simStepped = false;
    CHECK(r.step() && std::string(why(r.s)) == "settling" && !r.step(), "paused: one settling frame, then still");

    std::printf("-- a still screen is drawn once a second, whatever was missed --\n");
    const double wait = r.s.keepAliveIn(r.f.now);
    CHECK(wait > 0.9 && wait <= 1.0, "the keep-alive is due in %.3f s", wait);
    r.f.now += 1.0;
    CHECK(r.step() && std::string(why(r.s)) == "keep-alive", "after a second: drawn (%s)", why(r.s));
    CHECK(r.step() && !r.step(), "settled, then still: the unmarked write shows within a second");

    std::printf("-- a different world at the same check starts again --\n");
    r.s.stop(w);
    flecs::world w2;
    Run r2(w2);
    CHECK(r2.step() && std::string(why(r2.s)) == "a new world", "a new world draws (%s)", why(r2.s));

    if (g_failures) {
        std::printf("\nstill_frame_test: %d FAILURE(S)\n", g_failures);
        return 1;
    }
    std::printf("\nstill_frame_test: all passed\n");
    return 0;
}
