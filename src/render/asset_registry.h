#pragma once

#include "mesh.h"
#include "core/handle.h"
#include "core/logger.h"
#include "render/world/sort_key.h"

#include <cstdint>
#include <vector>

// AssetRegistry owns all loaded mesh assets and hands out handles.
//
// Components that want to use a mesh hold a MeshHandle (an 8-byte index)
// rather than the Mesh itself. This means many entities can share one mesh
// without duplicating GPU resources, and asset lifetime is centrally
// controlled.
//
// Slot reuse: when a mesh is removed via removeMesh(), its slot index is
// pushed onto a free list. The next addMesh() pops from the free list
// instead of growing the vector, keeping handle indices dense and avoiding
// unbounded growth during load/unload cycles.
//
// The "missing mesh" placeholder pattern: getMesh() returns nullptr for
// invalid or removed handles. Missing meshes will eventually be visualized
// as a magenta cube to make the problem visually obvious.
class AssetRegistry {
public:
    // maxId: the highest id it hands out. The draw's sort key holds a mesh id
    // in 21 bits (sort_key.h), and an id past that would alias another mesh:
    // refused here, where ids are made (WO-115). Smaller only in tests.
    explicit AssetRegistry(uint32_t maxId = rworld::kMaxMeshKey) : m_maxId(maxId) {
        m_meshes.emplace_back();  // slot 0 reserved — maps to invalid handle
    }

    // Register a mesh. Takes ownership of the GPU buffers via Mesh's move
    // semantics. Returns a handle that can be used to retrieve the mesh later.
    // Reuses freed slots when available; otherwise appends.
    // Index 0 is reserved as "invalid" (matches Handle's default).
    MeshHandle addMesh(Mesh&& mesh) {
        if (m_freeSlots.empty() && m_meshes.size() > m_maxId) {
            // Not moved from: the caller's Mesh releases its buffers as usual.
            LOG_ERROR("AssetRegistry", "%s: refused, %u meshes are live, the most a draw's sort "
                      "key can tell apart; unload some first",
                      mesh.sourcePath.empty() ? "a mesh" : mesh.sourcePath.c_str(), m_maxId);
            return MeshHandle{};
        }
        ++m_revision;
        if (!m_freeSlots.empty()) {
            uint32_t slot = m_freeSlots.back();
            m_freeSlots.pop_back();
            m_meshes[slot] = std::move(mesh);
            return MeshHandle{ slot };
        }
        m_meshes.push_back(std::move(mesh));
        return MeshHandle{ static_cast<uint32_t>(m_meshes.size() - 1) };
    }

    // Release a mesh and return its slot to the free list.
    // The Mesh destructor handles GPU resource cleanup via RAII.
    // Returns true if the mesh was actually removed, false if the handle
    // was invalid or already removed.
    bool removeMesh(MeshHandle h) {
        if (!h.valid() || h.id >= m_meshes.size()) return false;
        // Already removed: a mesh behind the renderer contract has no buffers,
        // only its record (meshRecord), and is let go all the same.
        if (!m_meshes[h.id].valid() && !m_meshes[h.id].hasBounds()) return false;
        ++m_revision;
        m_meshes[h.id] = Mesh{};   // RAII releases the GPU buffers
        m_freeSlots.push_back(h.id);
        return true;
    }

    // Retrieve a mesh by handle. Returns nullptr if the handle is invalid,
    // out of range, or was removed.
    const Mesh* getMesh(MeshHandle h) const {
        if (h.id < m_meshes.size() && m_meshes[h.id].valid()) {
            return &m_meshes[h.id];
        }
        return nullptr;  // TODO: return placeholder mesh once we build one
    }

    // A live mesh's record, GPU buffers or not: what a scene saves of it (its
    // source path) is there on a headless host too, whose primitives have no
    // buffers (WO-124). getMesh is for drawing; a save that used it wrote a
    // headless world's primitives with no mesh at all (BUG-0266). A removed
    // slot is reset: no buffers, no bounds, so null.
    const Mesh* meshRecord(MeshHandle h) const {
        if (!h.valid() || h.id >= m_meshes.size()) return nullptr;
        const Mesh& m = m_meshes[h.id];
        return m.valid() || m.hasBounds() ? &m : nullptr;
    }

    // A mesh's local bounds, GPU buffers or not: a headless host's primitives
    // have none (WO-124). A removed slot is reset, and has no bounds.
    bool meshBounds(MeshHandle h, bx::Vec3& lo, bx::Vec3& hi) const {
        if (!h.valid() || h.id >= m_meshes.size() || !m_meshes[h.id].hasBounds()) return false;
        lo = m_meshes[h.id].boundsMin;
        hi = m_meshes[h.id].boundsMax;
        return true;
    }

    // Number of live (non-removed) meshes, excluding reserved slot 0.
    size_t meshCount() const {
        return m_meshes.size() - 1 - m_freeSlots.size();
    }

    // Free all GPU resources and reset the free list. Called at engine shutdown.
    // Mesh destructors do the actual work via RAII.
    void clear() {
        ++m_revision;
        m_meshes.clear();
        m_freeSlots.clear();
        // Re-reserve slot 0. Every constructor seeds it because handle id 0 is
        // the INVALID sentinel (core/handle.h: valid() is id != 0), and clearing
        // it left the registry unusable in two ways: count() computes
        // size()-1-free and underflowed to SIZE_MAX, and the next add() handed
        // back id 0 — an invalid handle for a resource that really exists, making
        // it permanently unreachable. Only latent because clear() is called once,
        // at shutdown.
        m_meshes.emplace_back();
    }

    // Bumped by every add and remove. What a mesh or skeleton handle resolves
    // to can change without any component changing, so a reader that keeps
    // a copy (the retained render scene, WO-072) re-reads everything when
    // this moves.
    uint64_t revision() const { return m_revision; }

private:
    uint32_t m_maxId;
    uint64_t m_revision = 0;
    std::vector<Mesh>     m_meshes;     // Index = handle id. Slot 0 is unused.
    std::vector<uint32_t> m_freeSlots;  // Indices of removed slots available for reuse.
};
