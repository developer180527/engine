#pragma once
#include <vector>
#include "core/handle.h"
#include "core/logger.h"
#include "material.h"
#include "render/world/sort_key.h"

class MaterialRegistry {
public:
    // maxId: the highest id it hands out. The draw's sort key holds a material
    // id in 16 bits (sort_key.h), and an id past that would alias another
    // material: sameBatch would draw both with one bound. So the limit is
    // refused here, where ids are made (WO-115). Smaller only in tests.
    explicit MaterialRegistry(uint32_t maxId = rworld::kMaxMaterialKey) : m_maxId(maxId) {
        m_materials.emplace_back();  // slot 0 reserved
        m_occupied.push_back(false); // slot 0 is not a real material
    }

    // Register a material. Reuses freed slots when available; otherwise appends.
    // Full (maxId live materials): refused, logged naming `what`, and an
    // invalid handle returned, so the caller draws as for a missing material.
    MaterialHandle addMaterial(Material m, const char* what = nullptr) {
        ++m_revision;
        if (!m_freeSlots.empty()) {
            uint32_t slot = m_freeSlots.back();
            m_freeSlots.pop_back();
            m_materials[slot] = std::move(m);
            m_occupied[slot]  = true;
            return MaterialHandle{ slot };
        }
        if (m_materials.size() > m_maxId) {
            LOG_ERROR("MaterialRegistry", "%s: refused, %u materials are live, the most a draw's "
                      "sort key can tell apart; unload some first", what ? what : "a material", m_maxId);
            return MaterialHandle{};
        }
        m_materials.push_back(std::move(m));
        m_occupied.push_back(true);
        return MaterialHandle{ static_cast<uint32_t>(m_materials.size() - 1) };
    }

    // Release a material and return its slot to the free list.
    // Material has no GPU resources — this just frees the slot for reuse.
    bool removeMaterial(MaterialHandle h) {
        if (!h.valid() || h.id >= m_materials.size()) return false;
        if (!m_occupied[h.id]) return false;  // already removed
        ++m_revision;
        m_materials[h.id] = Material{};
        m_occupied[h.id]  = false;
        m_freeSlots.push_back(h.id);
        return true;
    }

    const Material* getMaterial(MaterialHandle h) const {
        if (!h.valid() || h.id >= m_materials.size()) return nullptr;
        if (!m_occupied[h.id]) return nullptr;
        return &m_materials[h.id];
    }

    // Number of live (non-removed) materials, excluding reserved slot 0.
    size_t materialCount() const {
        return m_materials.size() - 1 - m_freeSlots.size();
    }

    // Bumped by every add, remove and clear: a frame drawn before it may
    // differ from one drawn after (the runtime's still-frame check).
    uint64_t revision() const { return m_revision; }

    void clear() {
        ++m_revision;
        m_materials.clear();
        m_occupied.clear();
        m_freeSlots.clear();
        // Re-reserve slot 0. Every constructor seeds it because handle id 0 is
        // the INVALID sentinel (core/handle.h: valid() is id != 0), and clearing
        // it left the registry unusable in two ways: count() computes
        // size()-1-free and underflowed to SIZE_MAX, and the next add() handed
        // back id 0 — an invalid handle for a resource that really exists, making
        // it permanently unreachable. Only latent because clear() is called once,
        // at shutdown.
        m_materials.emplace_back();
        m_occupied.push_back(false);
    }

private:
    std::vector<Material> m_materials;
    std::vector<bool>     m_occupied;   // Parallel to m_materials; needed because Material lacks valid().
    std::vector<uint32_t> m_freeSlots;  // Indices of removed slots available for reuse.
    uint32_t              m_maxId;
    uint64_t              m_revision = 0;
};
