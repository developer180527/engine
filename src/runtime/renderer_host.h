#pragma once
// ── The engine's side of the renderer contract: assets as cooked bytes ──────
// What an EngRendererProvider is handed as `host` (include/eng/eng_renderer.h,
// DR-0039 contract 2): a renderer asks for an asset by id and gets the cooked
// bytes of the profile `engine-cooked`, read through the content mount.
//
//   - a mesh: the engine's mesh id, its bytes the cooked file it was loaded
//     from (Mesh::sourcePath). The built-in meshes have none: NOT_FOUND, and
//     a renderer draws its own.
//   - a material: the cooked .material it was loaded from, or, for one made
//     in code, its .material's bytes made from it (Sources::materialBytes).
//   - a texture, or any other kind found by path (find_asset): ids this host
//     gives, one per path, for the life of the host.
//
// An asset's bytes stay as they were while any acquire of it is held, reloaded
// or not; the next acquire after the last release reads them again. What
// changed is told to the renderer in the next packet (reloaded(), take()).
// Frame thread only, as every renderer call is.
#include <eng/eng_renderer.h>

#include <cstdint>
#include <filesystem>
#include <functional>
#include <string>
#include <unordered_map>
#include <vector>

class EngineRuntime;

class RendererHost {
public:
    // Where the engine's ids are: the cooked file a mesh or material came from,
    // or empty for none.
    struct Sources {
        std::function<std::filesystem::path(uint32_t mesh)> meshPath;
        std::function<std::filesystem::path(uint32_t material)> materialPath;
        // A material with no cooked file (one made in code): its .material
        // bytes, or false for none.
        std::function<bool(uint32_t material, std::vector<uint8_t>& bytes)> materialBytes;
        // An entity's bone palette and its matrix count, or false for no pose.
        std::function<bool(EngEntity entity, const float*& matrices, uint32_t& bones)> pose;
    };
    explicit RendererHost(Sources sources);
    // The runtime's: its meshes' and materials' files, a material made in
    // code made into a .material's bytes, and the sim world's bone palettes.
    static Sources sourcesOf(EngineRuntime& rt);
    RendererHost(const RendererHost&) = delete;
    RendererHost& operator=(const RendererHost&) = delete;

    const EngRendererHost* table() const { return &m_table; }

    // An asset changed or went: in the next packet's reloaded_assets.
    void reloaded(EngAsset a);
    // A cooked file changed: every asset read from it, as reloaded().
    void fileChanged(const std::filesystem::path& p);
    // This frame's reloaded assets, valid until the next take().
    const std::vector<EngAsset>& take();
    // What take() handed out, told again next frame: the packet carrying it
    // was refused, so the renderer never read it.
    void untake();

    int held() const;   // acquires not yet released
    // Around the renderer's extract (RendererDriver): get_pose answers only
    // inside it, as the contract says.
    void setExtracting(bool on) { m_extracting = on; }
    static constexpr const char* kProfile = "engine-cooked";

private:
    struct Entry {
        std::filesystem::path path;
        std::string name;        // path as text, for EngAssetBytes::name
        std::vector<uint8_t> bytes;
        uint32_t holds = 0;
        uint32_t revision = 0;
        bool stale = true;       // read again at the next acquire with none held
    };
    EngResult acquire(EngAsset a, EngAssetBytes* out);
    void release(EngAsset a);
    EngResult find(EngAssetKind kind, const char* path, EngAsset* out);
    std::filesystem::path pathOf(EngAsset a) const;

    Sources m_sources;
    EngRendererHost m_table{};
    std::unordered_map<EngAsset, Entry> m_entries;
    std::unordered_map<std::string, EngAsset> m_byPath;   // found by path
    std::vector<std::filesystem::path> m_found;          // [id - 1] by kind's own counter
    std::vector<EngAsset> m_reloaded, m_taken;
    bool m_extracting = false;
};
