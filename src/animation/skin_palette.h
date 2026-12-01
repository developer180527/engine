#pragma once
// ── SkinPalettePool — bone palettes, out of the ECS component ────────────────
//
// A bone palette was mat4[128] = 8 KB. It used to live INSIDE the SkinnedMesh
// component, and that made the component 8 200 bytes — 64 cache lines, more
// than a page.
//
// The cost was not in the animation. It was in the ITERATION: the renderer's
// extraction query takes SkinnedMesh as a term and reads five bytes of it per
// entity (`skeleton`, `hasSkinMatrices`), so every byte the component carried
// was stride the renderer paid for and never looked at. Measured on the real
// component at 20 000 entities, reading the handle cost 15.8x more with the
// palette inline than with it out of line, and the ratio grew with entity
// count — the signature of falling out of cache rather than of doing work.
//
// So the palette moves here and the component keeps a SLOT. Storage is
// CHUNKED and never reallocated: a pointer handed to the renderer must stay
// valid while the GPU upload reads it, and a std::vector that grows would
// invalidate every outstanding pointer at the worst possible moment.
//
// ── at() TAKES NO LOCK, AND THAT IS THE WHOLE POINT ─────────────────────────
// The first version guarded `at()` with the pool mutex to make reading the
// chunk vector safe. That is correct and it is also a serialization point in
// the one place that must not have one: `Renderer::buildView` calls `at()` once
// per skinned item from inside `jobs::parallelFor`, so every worker thread
// queued on a single mutex — on the exact path this class exists to speed up.
//
// The fix is a published pointer table rather than a lock. Chunk pointers live
// in a fixed-capacity array of atomics: `acquire` allocates a chunk and
// releases the pointer into the table, `at` acquires it. The vector of
// unique_ptrs stays behind the mutex for OWNERSHIP only and is never read on
// the hot path. Fixed capacity is what makes the table safe to index without a
// lock; kMaxChunks * chunkSlots(c) is a class's hard palette ceiling, and running out
// returns kNoSlot, which every caller already handles (the animator clears
// hasSkinMatrices and the item draws unskinned rather than wrong).
//
// Slots are recycled through a free list. Acquisition is lazy (the animator
// takes one the first time it writes an entity), and release happens from the
// SkinnedMesh remove hook — which AnimatorSystem installs on EVERY world it
// ticks, not just the one it was init()ed with. Component hooks are world
// state, so registering only on the editor world leaked one palette per
// animated entity per play session, forever.
#include "core/bone_limit.h"

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <mutex>
#include <vector>

namespace anim {

// ── SIZE CLASSES (WO-053) ───────────────────────────────────────────────────
// A palette holds the WHOLE skeleton, up to kMaxSkeletonBones (1 024 bones,
// 64 KB). One fixed size would cost every 20-bone prop what a 1 024-bone hero
// costs, so a palette comes from the smallest of six classes that fits:
// 32, 64, 128, 256, 512, 1 024 bones (2 KB .. 64 KB). Each class is its own
// chunked pool, exactly the design above, and a slot carries its class in its
// top four bits, so at() and bonesAt() stay a few instructions and lock-free.
// kNoSlot's top nibble (0xF) is no class.
class SkinPalettePool {
public:
    static constexpr int      kMaxBones      = ::kMaxSkeletonBones;   // core/bone_limit.h
    static constexpr int      kClasses       = 6;
    static constexpr int      kMinClassBones = 32;
    static constexpr uint32_t kNoSlot        = 0xFFFFFFFFu;
    static constexpr uint32_t kClassShift    = 28;
    static constexpr uint32_t kIndexMask     = (1u << kClassShift) - 1;
    // Every class's chunk is the same 512 KB (64 palettes of 128 bones, as
    // before classes), so a growing pool allocates in the same steps.
    static constexpr uint32_t kChunkBytes    = 512u * 1024u;
    // Per class. kMaxChunks * chunkSlots(c) is that class's hard ceiling, and
    // running out returns kNoSlot, which every caller already handles (the
    // animator clears hasSkinMatrices and the item draws unskinned rather than
    // wrong). The cap makes the pointer tables fixed-size arrays (see the note
    // above), it does not ration memory: 512 MB of palettes per class.
    static constexpr uint32_t kMaxChunks     = 1024;

    static constexpr int bonesOfClass(int c) { return kMinClassBones << c; }
    static constexpr int floatsOfClass(int c) { return bonesOfClass(c) * 16; }
    static constexpr uint32_t chunkSlots(int c) {
        return kChunkBytes / (uint32_t)(floatsOfClass(c) * sizeof(float));
    }
    static constexpr uint32_t maxSlots(int c) { return kMaxChunks * chunkSlots(c); }
    // The smallest class holding `bones`, or -1 past kMaxBones.
    static constexpr int classFor(int bones) {
        for (int c = 0; c < kClasses; ++c)
            if (bones <= bonesOfClass(c)) return c;
        return -1;
    }

    // A palette of at least `bones` matrices, or kNoSlot past kMaxBones or at
    // the class's ceiling.
    uint32_t acquire(int bones) {
        const int c = classFor(bones < 1 ? 1 : bones);
        if (c < 0) return kNoSlot;
        Class& k = m_class[c];
        std::lock_guard<std::mutex> lk(m_mtx);
        if (!k.free.empty()) {
            const uint32_t i = k.free.back();
            k.free.pop_back();
            k.isFree[i] = 0;
            return slotOf(c, i);
        }
        if (k.next >= maxSlots(c)) return kNoSlot;    // ceiling; caller degrades
        const uint32_t i     = k.next++;
        const uint32_t chunk = i / chunkSlots(c);
        while (k.chunks.size() <= chunk) {
            auto block = std::make_unique<float[]>((size_t)chunkSlots(c) * floatsOfClass(c));
            // PUBLISH LAST. The raw pointer becomes visible to a lock-free at()
            // the moment this store lands, so the allocation must be complete
            // first — release/acquire is what orders that.
            k.ptr[k.chunks.size()].store(block.get(), std::memory_order_release);
            k.chunks.push_back(std::move(block));
        }
        k.isFree.resize(k.next, 0);
        k.isFree[i] = 0;
        return slotOf(c, i);
    }

    void release(uint32_t slot) {
        const int c = classOf(slot);
        if (c < 0) return;
        Class& k = m_class[c];
        const uint32_t i = slot & kIndexMask;
        std::lock_guard<std::mutex> lk(m_mtx);
        if (i >= k.next) return;
        // A DOUBLE RELEASE MUST BE A NO-OP. Pushing a slot onto the free list
        // twice hands the same palette to two entities, which is not a leak but
        // silent corruption: two skeletons writing one buffer, and whichever
        // animated last wins for both. Cheaper to make impossible than to debug.
        if (k.isFree[i]) return;
        k.isFree[i] = 1;
        k.free.push_back(i);
    }

    // Stable for the lifetime of the slot, and bonesAt(slot) matrices long.
    // Null for kNoSlot so callers can pass an unacquired component straight
    // through.
    //
    // LOCK-FREE: reads one atomic chunk pointer. Chunks are never moved and
    // never freed, and a slot belongs to exactly one entity, so no two threads
    // touch one palette. See the header note for why this matters.
    float* at(uint32_t slot) const {
        const int c = classOf(slot);
        if (c < 0) return nullptr;
        const uint32_t i = slot & kIndexMask;
        if (i >= maxSlots(c)) return nullptr;
        float* base = m_class[c].ptr[i / chunkSlots(c)].load(std::memory_order_acquire);
        if (!base) return nullptr;
        return base + (size_t)(i % chunkSlots(c)) * floatsOfClass(c);
    }

    // How many matrices the slot's palette holds: its class's size, 0 for
    // kNoSlot. From the slot's bits alone, so lock-free.
    static int bonesAt(uint32_t slot) {
        const int c = classOf(slot);
        return c < 0 ? 0 : bonesOfClass(c);
    }

    size_t slotsInUse() const {
        std::lock_guard<std::mutex> lk(m_mtx);
        size_t n = 0;
        for (const Class& k : m_class) n += (size_t)k.next - k.free.size();
        return n;
    }
    size_t bytesResident() const {
        std::lock_guard<std::mutex> lk(m_mtx);
        size_t n = 0;
        for (const Class& k : m_class) n += k.chunks.size() * (size_t)kChunkBytes;
        return n;
    }

private:
    static constexpr uint32_t slotOf(int c, uint32_t i) { return ((uint32_t)c << kClassShift) | i; }
    static constexpr int classOf(uint32_t slot) {
        const uint32_t c = slot >> kClassShift;
        return c < (uint32_t)kClasses ? (int)c : -1;
    }

    struct Class {
        std::vector<std::unique_ptr<float[]>> chunks;   // ownership only
        // The hot-path view of the same memory. Written under m_mtx, read without.
        std::atomic<float*>                   ptr[kMaxChunks] = {};
        std::vector<uint32_t>                 free;
        std::vector<uint8_t>                  isFree;   // free-list membership
        uint32_t                              next = 0;
    };
    mutable std::mutex m_mtx;
    Class              m_class[kClasses];
};
static_assert(SkinPalettePool::bonesOfClass(SkinPalettePool::kClasses - 1) == SkinPalettePool::kMaxBones,
              "the largest class holds the largest skeleton");
static_assert(SkinPalettePool::maxSlots(0) <= SkinPalettePool::kIndexMask, "a slot's index fits below its class bits");
static_assert(SkinPalettePool::chunkSlots(SkinPalettePool::kClasses - 1) >= 1, "a chunk holds a largest palette");

// Process-wide, like the profiler: the pool is referenced from the animator
// (writer), the renderer's extraction (reader) and the component remove hook,
// and threading a pointer through all three — including across the kit C API —
// would buy nothing. Palettes are runtime-only state that never serializes.
inline SkinPalettePool& skinPalettes() {
    static SkinPalettePool pool;
    return pool;
}

} // namespace anim
