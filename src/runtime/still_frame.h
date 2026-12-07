#pragma once
// ── still_frame — whether this frame would show the last one again ───────────
// The owner's rule for idle cost: a cost optimised to the limit is eliminated.
// A title screen, a pause menu or a game over over a frozen world drew the same
// picture at the display's refresh, at 14 % of a core (Instruments,
// 2026-12-06). So a program's frame is drawn only for a reason, and with none
// it is not drawn, not presented, and the loop waits for input.
//
// The reasons, each seen without looking at a pixel:
//   * the picture is still interpolating: a change was reported and no fixed
//     step since has reported none, and the interpolation fraction moved.
//     The renderer lerps PrevTransform to Transform by it, so a moving
//     object's matrix changes every frame between two steps with no write.
//     A step that reports nothing (the history snapshot marks only poses that
//     moved, WO-072) leaves every history equal to its pose: still. A running
//     world at rest is not drawn; it used to be, every frame, because "the
//     simulation stepped" was a reason (10 to 27 % of a core, 2026-12-07);
//   * a component that shapes the picture was written: Transform and its
//     history, the mesh, skin, LODs, camera, lights, grading, animator,
//     placeholder, and what moves an entity in or out of the draw (Disabled,
//     Prefab, a parent). Through the world's change streams, so a write in
//     place counts only when declared (WO-072), as for the retained scene;
//   * the UI built a frame (the screen's or a panel's) or made or freed an
//     image (GameUi::revision);
//   * a mesh, skeleton or material was added or removed, or an upload drained;
//   * draws were submitted from outside the scene, or debug lines queued;
//   * the window's size changed, or it was unseen and is seen again;
//   * the first frames of a world.
// Missing a reason would freeze the screen, so a still screen is still drawn
// once a second (kKeepAlive): a change nobody reported shows within a second,
// and costs one frame a second, not sixty.
//
// Here, not in the renderer: it knows flecs and the components (as
// render/retained_input.h does), and the runtime owns the loop that waits.
#include <cstdint>
#include <vector>

#include <flecs.h>

#include "components/animator.h"
#include "components/camera.h"
#include "components/change_stream.h"
#include "components/colour_grading.h"
#include "components/light.h"
#include "components/lod_mesh.h"
#include "components/mesh_placeholder.h"
#include "components/mesh_renderer.h"
#include "components/prev_transform.h"
#include "components/skinned_mesh.h"
#include "core/transform.h"

class StillFrame {
public:
    static constexpr double kKeepAlive = 1.0;   // seconds between frames with no reason
    static constexpr int    kStartFrames = 3;   // drawn regardless, per world

    // What the runtime saw this frame, besides the world.
    struct Frame {
        double   now = 0;               // seconds, the caller's clock
        bool     stepped = false;       // a fixed sim step ran this frame
        float    alpha = 1.0f;          // the renderer's interpolation fraction
        uint64_t uiRevision = 0;        // GameUi::revision(), 0 without UI
        uint64_t meshRevision = 0, skeletonRevision = 0, materialRevision = 0;
        bool     uploadDrained = false;
        bool     externalDraws = false; // submitted draws or debug lines
        int      width = 0, height = 0; // the framebuffer
        bool     wasUnseen = false;     // the last frame was not shown
    };

    // Whether this frame must be drawn, and why (a literal). Reads, and so
    // empties, this check's own change streams: call once a frame.
    bool needed(flecs::world& world, const Frame& f) {
        m_why = reason(world, f);
        if (m_why) m_lastDrawn = f.now;
        return m_why != nullptr;
    }
    // Why the last frame was drawn; nullptr when it was not.
    const char* why() const { return m_why; }
    // Seconds until the keep-alive frame is due.
    double keepAliveIn(double now) const {
        const double left = m_lastDrawn + kKeepAlive - now;
        return left > 0 ? left : 0;
    }

    // Ends the subscriptions. Only while `world` is alive.
    void stop(flecs::world& world) {
        changes::Streams* s = changes::Streams::of(world.c_ptr());
        if (s && m_started && s->epoch() == m_epoch)
            for (changes::StreamId id : m_streams) s->unsubscribe(id);
        m_streams.clear();
        m_started = false;
    }

private:
    const char* reason(flecs::world& world, const Frame& f) {
        // Read the streams first, every frame, so a reason found below does
        // not leave this frame's changes to be reported as the next one's.
        const bool fresh = subscribe(world);
        const bool written = drain(world);
        // Moving from a reported change until a step reports none: that step's
        // snapshot set every history to its pose, so no alpha moves a matrix.
        if (written) m_moving = true;
        else if (f.stepped) m_moving = false;
        const char* why = nullptr;
        if (fresh)                                   why = "a new world";
        else if (m_startFrames > 0)                  why = "starting";
        else if (written)                            why = "the world changed";
        else if (m_moving && f.alpha != m_alpha)     why = "interpolating";
        else if (f.uiRevision != m_uiRevision)       why = "the UI changed";
        else if (f.meshRevision != m_meshRevision || f.skeletonRevision != m_skeletonRevision ||
                 f.materialRevision != m_materialRevision || f.uploadDrained)
                                                     why = "an asset changed";
        else if (f.externalDraws)                    why = "draws were submitted";
        else if (f.width != m_width || f.height != m_height) why = "the window's size changed";
        else if (f.wasUnseen)                        why = "the window is seen again";
        else if (f.now - m_lastDrawn >= kKeepAlive)  why = "keep-alive";
        // No frame after the last change to flip it: the renderer presents a
        // frame at the end of its own render (BGFX_RESET_FLIP_AFTER_RENDER).
        if (m_startFrames > 0) --m_startFrames;
        m_alpha = f.alpha;
        m_uiRevision = f.uiRevision;
        m_meshRevision = f.meshRevision;
        m_skeletonRevision = f.skeletonRevision;
        m_materialRevision = f.materialRevision;
        m_width = f.width;
        m_height = f.height;
        return why;
    }

    // True when the streams were made now (a new world at this address too).
    bool subscribe(flecs::world& world) {
        changes::Streams& s = changes::Streams::ensure(world.c_ptr());
        if (m_started && m_epoch == s.epoch()) return false;
        m_streams.clear();
        const flecs::id_t ids[] = {
            world.id<Transform>(), world.id<PrevTransform>(),
            world.id<MeshRenderer>(), world.id<SkinnedMesh>(), world.id<LodMesh>(),
            world.id<Camera>(), world.id<Light>(), world.id<ColourGrading>(),
            world.id<Animator>(), world.id<MeshPlaceholder>(),
            flecs::Disabled, flecs::Prefab, ecs_pair(flecs::ChildOf, flecs::Wildcard),
        };
        for (flecs::id_t id : ids) m_streams.push_back(s.subscribe(id));
        m_epoch = s.epoch();
        m_started = true;
        m_startFrames = kStartFrames;
        m_moving = false;
        return true;
    }

    bool drain(flecs::world& world) {
        changes::Streams* s = changes::Streams::of(world.c_ptr());
        if (!s) return false;
        bool any = false;
        constexpr uint32_t kBatch = 256;
        changes::Change buf[kBatch];
        for (changes::StreamId id : m_streams) {
            uint32_t n;
            do {
                n = s->read(id, buf, kBatch);
                any = any || n > 0;
            } while (n == kBatch);
        }
        return any;
    }

    bool        m_started = false;
    uint64_t    m_epoch = 0;
    std::vector<changes::StreamId> m_streams;
    int         m_startFrames = 0;
    bool        m_moving = false;       // a history may differ from its pose
    float       m_alpha = 1.0f;
    const char* m_why = nullptr;
    double      m_lastDrawn = -1e9;
    uint64_t    m_uiRevision = 0, m_meshRevision = 0, m_skeletonRevision = 0, m_materialRevision = 0;
    int         m_width = 0, m_height = 0;
};
