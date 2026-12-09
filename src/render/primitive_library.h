#pragma once
#include "render/gpu.h"
#include <algorithm>
#include <vector>
#include <cmath>
#include <bx/math.h>
#include "render/vertex.h"
#include "render/asset_registry.h"
#include "render/mesh.h"

// ── PrimitiveLibrary ───────────────────────────────────────────────────────
// Generates procedural GPU meshes (Cube, Plane, Sphere) at startup and
// registers them with the AssetRegistry. Handles persist for the session.
// sourcePath = "engine://primitive/<name>" identifies them for serialization.
class PrimitiveLibrary {
public:
    void init(AssetRegistry& assets) {
        m_cube   = buildCube(assets);
        m_plane  = buildPlane(assets);
        m_sphere = buildSphere(assets);
    }
    bool       ready()  const { return m_cube.valid(); }
    MeshHandle cube()   const { return m_cube;   }
    MeshHandle plane()  const { return m_plane;  }
    MeshHandle sphere() const { return m_sphere; }

    MeshHandle byName(const std::string& n) const {
        if (n == "cube")   return m_cube;
        if (n == "plane")  return m_plane;
        if (n == "sphere") return m_sphere;
        return {};
    }

    // ── Geometry, without a GPU ─────────────────────────────────────────────
    // Front faces are COUNTER-CLOCKWISE seen from outside, in the right-handed
    // world (render/view_math.h): every triangle's winding agrees with its
    // vertex normals. tests/cull_mode_test.cpp checks it for all three shapes.
    // The cube's ±Y faces and the plane used to be wound the other way. Nothing
    // showed it while macOS culled nothing (WO-032); once back faces were really
    // culled, the cube lost its top and bottom and the plane vanished from above.
    static void cubeGeometry(std::vector<Vertex>& v, std::vector<uint32_t>& idx) {
        // Each face: 4 verts, 2 tris — proper normals + UVs + tangents. The
        // winding is derived from the normal, so a face listed in either order
        // still comes out counter-clockwise from outside.
        auto face = [&](bx::Vec3 n, bx::Vec3 t,
                        bx::Vec3 p0, bx::Vec3 p1, bx::Vec3 p2, bx::Vec3 p3) {
            uint32_t b = (uint32_t)v.size();
            v.push_back(vert(p0,n,t,0,0)); v.push_back(vert(p1,n,t,1,0));
            v.push_back(vert(p2,n,t,1,1)); v.push_back(vert(p3,n,t,0,1));
            const bool ccw = bx::dot(bx::cross(bx::sub(p1, p0), bx::sub(p2, p0)), n) > 0.0f;
            if (ccw) idx.insert(idx.end(), {b,b+1,b+2, b,b+2,b+3});
            else     idx.insert(idx.end(), {b,b+2,b+1, b,b+3,b+2});
        };
        face({1,0,0},{0,0,1},  {1,-1,-1},{1, 1,-1},{1, 1,1},{1,-1,1});  // +X
        face({-1,0,0},{0,0,-1},{-1,-1,1},{-1,1, 1},{-1,1,-1},{-1,-1,-1}); // -X
        face({0,1,0},{1,0,0},  {-1,1,-1},{1, 1,-1},{1, 1,1},{-1,1, 1}); // +Y
        face({0,-1,0},{1,0,0}, {-1,-1,1},{1,-1, 1},{1,-1,-1},{-1,-1,-1}); // -Y
        face({0,0,1},{1,0,0},  {-1,-1,1},{1,-1, 1},{1, 1,1},{-1,1, 1}); // +Z
        face({0,0,-1},{-1,0,0},{1,-1,-1},{-1,-1,-1},{-1,1,-1},{1,1,-1}); // -Z
    }

    // XZ, normal +Y.
    static void planeGeometry(std::vector<Vertex>& verts, std::vector<uint32_t>& idx) {
        verts = {
            vert({-0.5f,0,-0.5f},{0,1,0},{1,0,0}, 0,0),
            vert({ 0.5f,0,-0.5f},{0,1,0},{1,0,0}, 1,0),
            vert({ 0.5f,0, 0.5f},{0,1,0},{1,0,0}, 1,1),
            vert({-0.5f,0, 0.5f},{0,1,0},{1,0,0}, 0,1),
        };
        idx = {0,2,1, 0,3,2};   // counter-clockwise seen from +Y
    }

    // UV sphere, stacks × slices.
    static void sphereGeometry(std::vector<Vertex>& verts, std::vector<uint32_t>& idx,
                               int stacks = 16, int slices = 16) {
        constexpr float PI = 3.14159265358979f;
        for (int i = 0; i <= stacks; ++i) {
            float phi = PI * i / stacks;
            for (int j = 0; j <= slices; ++j) {
                float theta = 2.f * PI * j / slices;
                float x = sinf(phi)*cosf(theta);
                float y = cosf(phi);
                float z = sinf(phi)*sinf(theta);
                float tx = -sinf(theta), tz = cosf(theta);
                verts.push_back(vert({x,y,z},{x,y,z},{tx,0,tz},
                    (float)j/slices, (float)i/stacks));
            }
        }
        for (int i = 0; i < stacks; ++i)
            for (int j = 0; j < slices; ++j) {
                uint32_t a = i*(slices+1)+j, b = a+slices+1;
                idx.insert(idx.end(),{a,a+1,b, a+1,b+1,b});
            }
    }

private:
    MeshHandle m_cube, m_plane, m_sphere;

    static Vertex vert(bx::Vec3 p, bx::Vec3 n, bx::Vec3 t, float u, float v) {
        Vertex x{};
        x.position[0]=p.x; x.position[1]=p.y; x.position[2]=p.z;
        x.normal[0]=n.x;   x.normal[1]=n.y;   x.normal[2]=n.z;
        x.tangent[0]=t.x;  x.tangent[1]=t.y;  x.tangent[2]=t.z; x.tangent[3]=1.f;
        x.uv[0]=u; x.uv[1]=v;
        return x;
    }

    static MeshHandle upload(AssetRegistry& assets,
                              std::vector<Vertex>&   verts,
                              std::vector<uint32_t>& idx,
                              const char* name) {
        auto* vm = gpu::copy(verts.data(), (uint32_t)(verts.size() * sizeof(Vertex)));
        auto* im = gpu::copy(idx.data(),   (uint32_t)(idx.size()   * sizeof(uint32_t)));
        gpu::VertexBufferHandle vbh = gpu::createVertexBuffer(vm, Vertex::kVertexFlags);
        gpu::IndexBufferHandle  ibh = gpu::createIndexBuffer(im, gpu::IndexFormat::U32);
        Mesh mesh(vbh, ibh, (uint32_t)idx.size());
        mesh.sourcePath  = std::string("engine://primitive/") + name;
        mesh.doubleSided = false;

        // BOUNDS, from the vertices we already have in hand. Without them
        // Mesh::boundsMin/Max stay at +/-infinity, hasBounds() is false, and the
        // frustum test treats the mesh as "never cull" — so EVERY primitive was
        // exempt from culling, in the main pass and the shadow pass alike. A
        // 2 000-cube scene reported "0 culled" against a light box only 44 units
        // wide, which is what exposed this. Imported meshes get bounds from their
        // importer; procedural ones had nobody to set them.
        if (!verts.empty()) {
            bx::Vec3 lo{ verts[0].position[0], verts[0].position[1], verts[0].position[2] };
            bx::Vec3 hi = lo;
            for (const Vertex& vtx : verts) {
                lo.x = std::min(lo.x, vtx.position[0]);
                lo.y = std::min(lo.y, vtx.position[1]);
                lo.z = std::min(lo.z, vtx.position[2]);
                hi.x = std::max(hi.x, vtx.position[0]);
                hi.y = std::max(hi.y, vtx.position[1]);
                hi.z = std::max(hi.z, vtx.position[2]);
            }
            mesh.boundsMin = lo;
            mesh.boundsMax = hi;
        }
        return assets.addMesh(std::move(mesh));
    }

    static MeshHandle buildCube(AssetRegistry& assets) {
        std::vector<Vertex> v; std::vector<uint32_t> idx;
        cubeGeometry(v, idx);
        return upload(assets, v, idx, "cube");
    }
    static MeshHandle buildPlane(AssetRegistry& assets) {
        std::vector<Vertex> v; std::vector<uint32_t> idx;
        planeGeometry(v, idx);
        return upload(assets, v, idx, "plane");
    }
    static MeshHandle buildSphere(AssetRegistry& assets) {
        std::vector<Vertex> v; std::vector<uint32_t> idx;
        sphereGeometry(v, idx);
        return upload(assets, v, idx, "sphere");
    }
};
