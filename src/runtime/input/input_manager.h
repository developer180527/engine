#pragma once
// ── InputManager — the engine's input policy layer ──────────────────────────
// Everything the hid module deliberately refuses to do, in one place:
//
//   ENDPOINT ELECTION   OSes split one physical device into several HID
//                       endpoints (collections). Endpoints share
//                       DeviceInfo.physId; the manager elects the FIRST
//                       endpoint that emits a given event type per physical
//                       group and drops that type from siblings — one click
//                       is one click, motion never double-counts.
//   SNAPSHOTS           beginTick(tickEndNs) folds events with
//                       timeNs <= tickEndNs into a deterministic POD
//                       InputSnapshot (key/button bitsets persist, deltas
//                       are per-tick). Same event stream in => bit-identical
//                       snapshots out — this is the multiplayer contract
//                       (prediction stores it, the wire carries it, rollback
//                       replays it). Later events stay staged for the next
//                       tick. The fixed step supplies tickEndNs from the
//                       frame's pump time (lastPumpNs) and its accumulator,
//                       never from a clock of its own (runtime/sim_clock.h).
//   LATE-LATCH LOOK     consumeLook() drains ALL accumulated raw mouse
//                       counts — including events newer than the last tick —
//                       for the camera at render time. Freshest possible
//                       aim; unsimulated and unsmoothed by design; does not
//                       perturb snapshot determinism (separate accumulator).
//   FOCUS GATE          raw HID is system-wide; when unfocused the manager
//                       drops presses/motion but still applies releases (no
//                       stuck keys on alt-tab).
//   ACTIONS + CONTEXTS  gameplay is input-agnostic: named actions
//                       (digital / axis1 / axis2) resolved through a context
//                       stack (top first; a blockLower context stops
//                       fall-through). Bindings come from the project's
//                       input.json — the developer wires devices to actions;
//                       code never sees a key.
//
// Threading: pump() / beginTick() / queries all happen on the sim thread.
// Sources hand over events that were produced on their own threads.

#include <cstdint>
#include <filesystem>
#include <fstream>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

#include "runtime/input/input_sources.h"

namespace input {

struct InputSnapshot {
    uint64_t tickEndNs   = 0;
    uint64_t keys[4]     = {};   // HID-usage bitset (0..255) — persists
    // Per-tick TRANSITION masks: a press+release landing inside ONE tick
    // leaves the held bitset unchanged (cur == prev) but must still fire
    // edge-triggered actions — high-frequency taps are real at 8kHz input
    // and 60Hz ticks. Reset every tick.
    uint64_t keysPressed[4]  = {};
    uint64_t keysReleased[4] = {};
    uint32_t mouseButtons = 0;   // bit N = button N held — persists
    uint32_t buttonsPressed = 0, buttonsReleased = 0;   // per-tick
    int32_t  mouseDx = 0, mouseDy = 0;   // raw counts within this tick
    int32_t  scrollX = 0, scrollY = 0;
    uint32_t _pad = 0;   // explicit: snapshots are memcmp'd/hashed/wired —
                         // NO indeterminate padding bytes allowed

    // ── SUB-TICK EDGES (CS2-style) ──────────────────────────────────────────
    // Every key/button transition folded into this tick, with its exact
    // microsecond offset from tick START. Gameplay can apply fire/ability
    // timing at the true moment inside the tick instead of snapping to the
    // boundary — up to a full tick of hit-reg quantization removed. Fixed
    // capacity, zeroed each tick (memcmp determinism); overflow drops the
    // extras (humans produce nowhere near 16 edges per 16ms).
    struct SubTickEdge {
        uint16_t code;       // HID usage (kind=0) or button index (kind=1)
        uint8_t  kind;       // 0 = key, 1 = mouse button
        uint8_t  down;       // 1 = press, 0 = release
        uint32_t offsetUs;   // microseconds since tick start
    };
    static constexpr uint32_t kMaxEdges = 16;
    SubTickEdge edges[kMaxEdges] = {};
    uint32_t    edgeCount = 0;
    uint32_t    _pad2     = 0;

    bool keyDown(uint16_t usage) const {
        return usage < 256 && (keys[usage >> 6] >> (usage & 63)) & 1;
    }
    bool keyPressed(uint16_t u) const {
        return u < 256 && (keysPressed[u >> 6] >> (u & 63)) & 1;
    }
    bool keyReleased(uint16_t u) const {
        return u < 256 && (keysReleased[u >> 6] >> (u & 63)) & 1;
    }
    bool buttonDown(uint16_t b) const {
        return b < 32 && (mouseButtons >> b) & 1;
    }
};

static_assert(sizeof(InputSnapshot) == 136 + 16 * 8 + 8,
              "InputSnapshot must stay padding-free POD (memcmp/hash/wire)");

enum class ActionType : uint8_t { Digital, Axis1, Axis2 };

class InputManager {
public:
    // Picks HidSource (raw) when the platform backend comes up, else
    // WindowSource. Loads projectRoot/input.json (scaffolds a default).
    void init(const std::filesystem::path& projectRoot);
    // Tests / replay: explicit source, bindings via loadConfigText().
    void initWithSource(std::unique_ptr<IInputSource> src);
    void shutdown();
    const char* sourceName() const { return m_source ? m_source->name() : "none"; }

    // ── Frame flow ─────────────────────────────────────────────────────────
    void pump();                        // poll source -> staging (per frame)
    void beginTick(uint64_t tickEndNs); // staging(<=tickEnd) -> snapshot
    // When pump() last collected input, in the input clock's nanoseconds; 0
    // before the first pump. No staged event is newer. The fixed step derives
    // its tick boundaries from this instead of reading a clock (sim_clock.h).
    uint64_t lastPumpNs() const { return m_lastPumpNs; }
    // After a frame's last step. From here to the next beginTick the actions
    // below answer for the whole FRAME: an edge in any of its ticks is an edge,
    // motion is the sum, and a frame with no tick has neither. Between a
    // beginTick and this they answer for that tick (BUG-0147). pump() begins
    // the frame.
    void endTicks() { m_frameView = true; }
    const InputSnapshot& snapshot() const { return m_cur; }
    const InputSnapshot& prevSnapshot() const { return m_prev; }

    // Late-latch look, cumulative model: totals only ever grow; consumers
    // diff against their own last-read value. consumeLook keeps the classic
    // single-consumer drain semantics via an internal cursor; multi-consumer
    // code (editor cameras, debug tools) reads lookTotal and diffs itself —
    // no consumer can starve another (API review fix).
    void consumeLook(float* dx, float* dy);
    void lookTotal(double* x, double* y) const;

    // ── Look by TIMESTAMP, for the fixed step's intent (WO-045) ─────────────
    // The totals above grow at PUMP time, so a consumer diffing them once per
    // tick gets a whole frame's motion in the first tick of a catch-up frame
    // and none in the rest. The tick-look queue keeps each accepted motion
    // event's time and counts until taken: takeTickLook(upTo) hands over the
    // motion stamped at or before `upTo` and forgets it. Pass kAllLook for
    // everything pumped (the frame's last step, so an ordinary frame delivers
    // exactly what diffing the total did, including motion stamped after the
    // step's boundary: look stays late-latched).
    //
    // OFF by default and empty when off. It has ONE consumer (the runtime's
    // intent sampler, enabled while a local controller is named), since taking
    // is destructive, and an unread queue would grow for the whole session.
    static constexpr uint64_t kAllLook = UINT64_MAX;
    // Turning it on starts from an empty queue: motion from before is not
    // this consumer's (the editor's mouse before Play, say).
    void setTickLook(bool on) {
        if (on == m_tickLookOn) return;
        m_tickLookOn = on; m_tickLook.clear();
    }
    void takeTickLook(uint64_t upToNs, float* dx, float* dy);

    void setFocused(bool f) { m_focused = f; }
    void setUICapture(bool keyboard, bool mouse) {
        m_uiKb = keyboard; m_uiMouse = mouse;
    }

    // ── Actions ────────────────────────────────────────────────────────────
    // Sub-tick: microsecond offset (from tick start) of the FIRST press
    // edge matching the action's bindings this tick; UINT32_MAX if none.
    uint32_t actionPressedOffsetUs(const char* name) const;

    bool  actionDown(const char* name) const;
    bool  actionPressed(const char* name) const;
    bool  actionReleased(const char* name) const;
    float axis1(const char* name) const;
    void  axis2(const char* name, float* x, float* y) const;
    void  pushContext(const char* name);
    void  popContext();

    // Bindings from JSON text (file loader + tests share this).
    bool loadConfigText(const std::string& jsonText);

    // ── Recording (dev tool + determinism harness) ─────────────────────────
    // Tees every ACCEPTED event (post-election/gates — what the sim actually
    // consumed) plus tick boundaries to a binary .irec file. Replaying the
    // stream through a fresh manager re-runs the same filters in the same
    // order and must produce bit-identical snapshots — the determinism
    // regression harness, and the seed of netcode input replay.
    bool startRecording(const std::filesystem::path& path);
    // False when the recording did not all reach the file (a full disk): the
    // .irec is short, and a host that asked for it says so (WO-107).
    bool stopRecording();
    bool recording() const { return m_record != nullptr; }

    // ── Latency stats (LatencyTracker channel reads + resets per frame) ────
    // All values ns, over ACCEPTED events this frame. Window-source events
    // are stamped at pump so they read ~0; real numbers come from the raw
    // hid path's hardware timestamps.
    struct LatencyStats {
        uint64_t events      = 0;   // accepted this frame
        uint64_t queueSumNs  = 0;   // sum(pumpTime - event.timeNs)
        uint64_t queueMaxNs  = 0;
        uint64_t tickLagNs   = 0;   // tickEnd - oldest event folded this tick
        uint64_t lookLagNs   = 0;   // consumeLook time - newest motion event
    };
    LatencyStats takeLatencyStats() {
        LatencyStats out = m_lat;
        m_lat = {};
        return out;
    }
    // Load (or scaffold) projectRoot/input.json. init() calls this when a
    // project is known at boot; hosts that open a project LATER (the editor
    // boots projectless) must call it again on project open.
    void loadProjectBindings(const std::filesystem::path& projectRoot);
    // The default actions (the scaffold's), held in memory with no file: a
    // code-first program has no project and so no input.json (WO-124).
    void loadDefaultBindings();
    // Whether the active contexts name this action.
    bool hasAction(const char* name) const { return resolve(name) != nullptr; }

private:
    struct Binding {
        enum Kind : uint8_t { KeyUsage, MouseButton, MouseMotion, Scroll } kind;
        uint16_t code  = 0;      // usage / button index
        float    scale = 1.0f;   // sign carries digital axis direction
        uint8_t  comp  = 0;      // axis2 component this binding feeds (0=x,1=y)
    };
    struct Action {
        std::string          name;
        ActionType           type;
        std::vector<Binding> binds;
    };
    struct Context {
        std::string         name;
        std::vector<Action> actions;
        bool                blockLower = false;
    };

    const Action* resolve(const char* name) const;
    float evalAxis(const Action& a, const InputSnapshot& s, int comp) const;
    bool  evalDigital(const Action& a, const InputSnapshot& s) const;
    bool  parseBinding(const std::string& spec, ActionType type, Binding* out);

    // Election (see header comment).
    void refreshEndpoints();
    bool accept(const hid::Event& e);

    std::unique_ptr<IInputSource> m_source;    // raw (hid), may be null
    std::unique_ptr<IInputSource> m_window;    // window fallback, always on
    uint64_t m_lastRawMotionNs = 0;            // hybrid routing (see .cpp)
    bool     m_rawMotionLive   = false;        // for handoff logging

    struct Endpoint { uint32_t physId; hid::DeviceClass cls; };
    std::unordered_map<uint32_t, Endpoint> m_endpoints;          // DeviceId ->
    std::unordered_map<uint64_t, uint32_t> m_elected;            // physId|type ->
    uint64_t m_lastDeviceGen = 0;   // last reconciled hotplug generation
    uint64_t m_lastPumpNs = 0;      // see lastPumpNs()

    std::vector<hid::Event> m_staging;   // pumped, not yet ticked
    InputSnapshot m_cur, m_prev;
    InputSnapshot m_frame, m_framePrev;   // this frame's ticks, added up; the one before
    bool          m_frameView = false;    // which of the two pairs actions answer for
    const InputSnapshot& now()    const { return m_frameView ? m_frame : m_cur; }
    const InputSnapshot& before() const { return m_frameView ? m_framePrev : m_prev; }

    double m_lookTotalX = 0.0, m_lookTotalY = 0.0;   // cumulative, never reset
    double m_lookCursorX = 0.0, m_lookCursorY = 0.0;  // consumeLook's position

    struct TimedLook { uint64_t timeNs; int32_t dx, dy; };
    bool                   m_tickLookOn = false;   // see takeTickLook
    std::vector<TimedLook> m_tickLook;             // pump order, not yet taken

    std::vector<Context> m_contexts;
    std::vector<size_t>  m_stack;        // indices into m_contexts, top=back

    bool m_focused = true, m_uiKb = false, m_uiMouse = false;

    std::unique_ptr<std::ofstream> m_record;   // open = recording
    LatencyStats m_lat;
    uint64_t m_newestMotionNs = 0;             // for look-lag measurement
};

} // namespace input
