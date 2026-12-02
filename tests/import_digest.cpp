// import_digest — what a front end makes of each file, as hashes (WO-101).
//
//   import_digest <assimp|cgltf> <file>...
//
// One line per file: the scene's parts hashed separately (nodes, meshes,
// materials, skeleton, clips, the dropped list) over their exact bytes, floats
// included, with the counts beside them. Run it before and after a third-party
// update and diff the two outputs: an unchanged line is an unchanged import,
// and a changed one says which part moved. Not a test: a tool for pin updates.
#include "assets/import/frontend_assimp.h"
#include "assets/import/frontend_cgltf.h"
#include "assets/import/imported_scene.h"

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

using namespace imp;

namespace {

struct Hash {
    uint64_t h = 1469598103934665603ull;
    void bytes(const void* p, size_t n) {
        const auto* b = static_cast<const unsigned char*>(p);
        for (size_t i = 0; i < n; ++i) { h ^= b[i]; h *= 1099511628211ull; }
    }
    template <class T> void pod(const T& v) { bytes(&v, sizeof v); }
    template <class T> void vec(const std::vector<T>& v) {
        pod((uint64_t)v.size());
        if (!v.empty()) bytes(v.data(), v.size() * sizeof(T));
    }
    void str(const std::string& s) { pod((uint64_t)s.size()); bytes(s.data(), s.size()); }
};

void texture(Hash& h, const TextureRef& t) {
    h.str(t.path); h.vec(t.embedded); h.vec(t.rgba); h.pod(t.width); h.pod(t.height); h.str(t.embeddedName);
}

}  // namespace

int main(int argc, char** argv) {
    if (argc < 3) { std::fprintf(stderr, "usage: import_digest <assimp|cgltf> <file>...\n"); return 2; }
    AssimpFrontend assimp;
    CgltfFrontend cgltf;
    const IImportFrontend& fe = std::strcmp(argv[1], "cgltf") == 0 ? static_cast<const IImportFrontend&>(cgltf)
                                                                    : static_cast<const IImportFrontend&>(assimp);
    for (int a = 2; a < argc; ++a) {
        const ImportResult r = fe.importScene(argv[a], {});
        if (!r) {
            std::printf("ERROR %s | %s\n", toString(r.error().kind), argv[a]);
            continue;
        }
        const ImportedScene& s = r.scene();
        Hash nodes, meshes, mats, skel, clips, dropped;
        for (const Node& n : s.nodes) { nodes.str(n.name); nodes.pod(n.parent); nodes.pod(n.local); nodes.vec(n.meshes); }
        size_t verts = 0, tris = 0;
        for (const Mesh& m : s.meshes) {
            meshes.str(m.name); meshes.vec(m.positions); meshes.vec(m.normals); meshes.vec(m.tangents);
            meshes.vec(m.uv0); meshes.vec(m.joints); meshes.vec(m.weights); meshes.vec(m.indices);
            meshes.vec(m.submeshes);
            verts += m.positions.size();
            tris += m.indices.size() / 3;
        }
        for (const Material& m : s.materials) {
            mats.str(m.name); mats.pod(m.baseColorFactor); mats.pod(m.roughness); mats.pod(m.metallic);
            texture(mats, m.baseColor); texture(mats, m.normal);
        }
        if (s.skeleton)
            for (const Bone& b : s.skeleton->bones) { skel.str(b.name); skel.pod(b.parent); skel.pod(b.bindLocal); skel.pod(b.inverseBind); }
        for (const Clip& c : s.clips) {
            clips.str(c.name); clips.pod(c.duration);
            for (const Track& t : c.tracks) { clips.str(t.bone); clips.vec(t.translation); clips.vec(t.rotation); clips.vec(t.scale); }
        }
        for (const Dropped& d : s.dropped) { dropped.pod(d.kind); dropped.pod(d.effect); dropped.pod(d.count); dropped.str(d.what); }
        std::printf("nodes %016llx meshes %016llx mats %016llx skel %016llx clips %016llx dropped %016llx"
                    " | %zu nodes %zu meshes %zu verts %zu tris %zu mats %zu bones %zu clips %zu dropped | %s\n",
                    (unsigned long long)nodes.h, (unsigned long long)meshes.h, (unsigned long long)mats.h,
                    (unsigned long long)skel.h, (unsigned long long)clips.h, (unsigned long long)dropped.h,
                    s.nodes.size(), s.meshes.size(), verts, tris, s.materials.size(),
                    s.skeleton ? s.skeleton->bones.size() : (size_t)0, s.clips.size(), s.dropped.size(), argv[a]);
    }
    return 0;
}
