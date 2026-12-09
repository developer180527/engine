// The engine's side of the renderer contract, end to end (WO-099): a cooked
// mesh loaded the engine's way (engLoadMesh), its bytes served by
// RendererHost, the primary camera made a view by RendererDriver, and
// forward-bgfx drawing it, read back through `capture`. No GPU device: 77.
#include "capi/eng_internal.h"
#include "render/asset_registry.h"
#include "render/bgfx_renderer_provider.h"
#include "render/mesh.h"
#include "render/primitive_library.h"
#include "render/vertex.h"
#include "runtime/renderer_driver.h"
#include "runtime/renderer_host.h"
#include "runtime/runtime.h"
#include "runtime/services/asset_service.h"

#include <assetlib/mesh_asset.h>
#include <assetlib/texture_asset.h>
#include <eng/eng_assets.h>
#include <eng/eng_components.h>
#include <eng/eng_engine.h>
#include <eng/eng_world.h>

#include <cstdio>
#include <filesystem>
#include <string>
#include <vector>

namespace {

int g_failures = 0;
void check(bool ok, const char* what) {
    std::printf("  %s  %s\n", ok ? "ok  " : "FAIL", what);
    if (!ok) ++g_failures;
}

void writeTexture(const std::filesystem::path& p, uint8_t r, uint8_t g, uint8_t b) {
    assetlib::TextureAsset t;
    t.header.width = t.header.height = 2;
    t.header.colourSpace = assetlib::kTexColourSrgb;
    for (int i = 0; i < 4; ++i) t.pixels.insert(t.pixels.end(), {r, g, b, 255});
    assetlib::saveTexture(t, p);
}

void writeCube(const std::filesystem::path& p, const char* texture) {
    assetlib::MeshAsset m;
    std::vector<Vertex> v;
    std::vector<uint32_t> idx;
    PrimitiveLibrary::cubeGeometry(v, idx);
    m.header.vertexFlags = Vertex::kVertexFlags;
    m.header.vertexStride = sizeof(Vertex);
    m.header.vertexCount = uint32_t(v.size());
    m.header.indexCount = uint32_t(idx.size());
    m.header.submeshCount = 1;
    m.header.materialCount = 1;
    for (int i = 0; i < 3; ++i) { m.header.boundsMin[i] = -1; m.header.boundsMax[i] = 1; }
    m.vertexData.assign(reinterpret_cast<const uint8_t*>(v.data()), reinterpret_cast<const uint8_t*>(v.data() + v.size()));
    m.indexData.assign(reinterpret_cast<const uint8_t*>(idx.data()),
                       reinterpret_cast<const uint8_t*>(idx.data() + idx.size()));
    assetlib::MeshSubmesh sub;
    sub.indexCount = m.header.indexCount;
    m.submeshes.push_back(sub);
    assetlib::CookedMaterial cm;
    cm.flags = assetlib::kMatFlag_HasBaseColor;
    std::snprintf(cm.baseColorPath, sizeof cm.baseColorPath, "%s", texture);
    m.materials.push_back(cm);
    assetlib::saveMesh(m, p);
}

}  // namespace

int main() {
    EngEngineDesc ed = ENG_INIT(EngEngineDesc);
    ed.api_version = ENG_API_VERSION;
    EngEngine* engine = nullptr;
    EngWorld* world = nullptr;
    if (engCreateEngine(&ed, &engine) != ENG_OK || engCreateWorld(engine, nullptr, &world) != ENG_OK) {
        std::printf("FAIL: no headless engine: %s\n", engGetLastErrorMessage());
        return 1;
    }
    EngineRuntime* rt = engInternalRuntime(engine);
    const std::filesystem::path dir = std::filesystem::temp_directory_path() / "eng_renderer_driver_test";
    std::filesystem::create_directories(dir);
    writeTexture(dir / "red.ctex", 255, 0, 0);
    writeCube(dir / "cube.cmesh", "red.ctex");

    RendererHost host({[rt](uint32_t id) {
                           const Mesh* m = rt->ctx().assets.getMesh(MeshHandle{id});
                           return m ? std::filesystem::path(m->sourcePath) : std::filesystem::path{};
                       },
                       [rt](uint32_t id) { return rt->assetService().cookedMaterialPath(MaterialHandle{id}); }});
    // The renderer first: the engine's AssetService still uploads what it loads,
    // and a headless engine has no device until forward-bgfx makes one. Behind
    // the contract the engine will keep meshes on the CPU (WO-099's log).
        RendererDriver driver;
    std::string why;
    if (!driver.create(engRendererForwardBgfxProvider(), world, host, why)) {
        std::printf("skip: %s\n", why.c_str());
        engDestroyWorld(world);
        engDestroyEngine(engine);
        return g_failures ? 1 : 77;
    }
    std::printf("the engine's host\n");
    uint32_t mesh = 0, cubePrimitive = 0;
    check(engLoadMesh(world, (dir / "cube.cmesh").string().c_str(), &mesh) == ENG_OK && mesh,
          "a cooked mesh loaded the engine's way");
    engGetPrimitiveMesh(world, ENG_PRIMITIVE_CUBE, &cubePrimitive);
    const EngRendererHost* h = host.table();
    EngAssetBytes b{};
    b.struct_size = sizeof b;
    check(h->acquire_asset(h->user, ENG_ASSET(ENG_ASSET_KIND_MESH, mesh), &b) == ENG_OK && b.size > 80 &&
              b.kind == ENG_ASSET_KIND_MESH && std::string(b.profile) == "engine-cooked",
          "the mesh's bytes, its kind, in engine-cooked");
    check(host.held() == 1, "held once");
    h->release_asset(h->user, ENG_ASSET(ENG_ASSET_KIND_MESH, mesh));
    check(host.held() == 0, "released");
    check(h->acquire_asset(h->user, ENG_ASSET(ENG_ASSET_KIND_MESH, cubePrimitive), &b) == ENG_ERROR_NOT_FOUND,
          "a built-in mesh has no bytes: NOT_FOUND");
    check(h->acquire_asset(h->user, ENG_ASSET(ENG_ASSET_KIND_MATERIAL, 3), &b) == ENG_ERROR_NOT_FOUND,
          "a material with no cooked file: NOT_FOUND");
    EngAsset tex = 0, again = 0, none = 0;
    const std::string texPath = (dir / "red.ctex").generic_string();
    check(h->find_asset(h->user, ENG_ASSET_KIND_TEXTURE, texPath.c_str(), &tex) == ENG_OK &&
              ENG_ASSET_KIND_OF(tex) == ENG_ASSET_KIND_TEXTURE &&
              h->find_asset(h->user, ENG_ASSET_KIND_TEXTURE, (dir / "." / "red.ctex").string().c_str(), &again) ==
                  ENG_OK &&
              again == tex,
          "a texture found by path, the same id for the same file");
    check(h->find_asset(h->user, ENG_ASSET_KIND_TEXTURE, (dir / "nope.ctex").string().c_str(), &none) ==
              ENG_ERROR_NOT_FOUND,
          "no such file: NOT_FOUND");
    check(h->find_asset(h->user, ENG_ASSET_KIND_MESH, texPath.c_str(), &none) == ENG_ERROR_NOT_FOUND,
          "meshes are named by id, never found");

    std::printf("the engine's frame, through forward-bgfx\n");
    const EngComponent cT = engFindComponent(world, "core.Transform");
    const EngComponent cM = engFindComponent(world, "core.MeshRenderer");
    const EngComponent cL = engFindComponent(world, "core.Light");
    const EngComponent cC = engFindComponent(world, "core.Camera");
    EngEntity cube = 0, sun = 0, camera = 0;
    EngTransform at{{0, 0, 0}, {0, 0, 0, 1}, {0.5f, 0.5f, 0.5f}};
    engCreateEntity(world, "cube", &cube);
    engAddComponent(world, cube, cT, &at, sizeof at);
    EngMeshRenderer mr{mesh, 0};
    engAddComponent(world, cube, cM, &mr, sizeof mr);
    EngTransform still{{0, 0, 0}, {0, 0, 0, 1}, {1, 1, 1}};
    engCreateEntity(world, "sun", &sun);
    engAddComponent(world, sun, cT, &still, sizeof still);
    engAddComponent(world, sun, cL, nullptr, 0);
    EngTransform eye{{0, 0, 4}, {0, 0, 0, 1}, {1, 1, 1}};   // looking down -Z, at the cube
    engCreateEntity(world, "camera", &camera);
    engAddComponent(world, camera, cT, &eye, sizeof eye);
    EngCamera cam{};
    engAddComponent(world, camera, cC, nullptr, 0);
    engGetComponent(world, camera, cC, &cam, sizeof cam);
    cam.clear_color[0] = cam.clear_color[1] = 0;   // blue
    cam.clear_color[2] = 1;
    engSetComponent(world, camera, cC, &cam, sizeof cam);

    const EngSurface s = driver.createOffscreen(32, 32, why);
    check(s != 0, "an offscreen surface");
    auto* cap = static_cast<const EngRendererCapture*>(driver.part(ENG_RENDERER_CAPTURE, 1));
    std::vector<unsigned char> px(32 * 32 * 4);
    uint64_t index = 0;
    bool released = true, framesOk = true;
    auto picture = [&]() {
        for (int n = 0; n < 20; ++n) {
            EngRenderView v;
            if (!RendererDriver::primaryView(rt->simWorld(), s, rt->luts(), rt->project().projectRoot, v)) {
                framesOk = false;
                return false;
            }
            v.exposure *= 0.1f;   // the white light's lit face under 255
            RendererDriver::Frame f;
            f.index = ++index;
            bool presented = false;
            if (driver.frame(&v, 1, f, presented, why) != ENG_OK) {
                framesOk = false;
                return false;
            }
            released = released && host.held() == 0;
            uint64_t size = px.size();
            if (n >= 6 && cap && cap->read_pixels(driver.self(), s, px.data(), &size) == ENG_OK) return true;
        }
        return false;
    };
    const unsigned char* c = &px[(16 * 32 + 16) * 4];
    const unsigned char* corner = &px[(1 * 32 + 1) * 4];
    check(picture() && framesOk, "frames from the primary camera, read back");
    const bool blueCorner = corner[0] == 0 && corner[1] == 0 && corner[2] > 40;
    check(c[0] > 60 && c[0] > c[1] + 20 && c[0] > c[2] + 20 && blueCorner,
          "the loaded cube at the centre with its red texture, the camera's blue clear around it");
    eye.position.x = 50;
    engSetComponent(world, camera, cT, &eye, sizeof eye);
    picture();
    check(c[0] == 0 && c[1] == 0 && c[2] > 40, "the camera moved away: the view follows it");
    eye.position.x = 0;
    engSetComponent(world, camera, cT, &eye, sizeof eye);
    {   // Orthographic, ortho_size 1: half the height, so the cube (0.5 each
        // way) fills the middle half of the picture, rows 8 to 24.
        EngCamera ortho = cam;
        ortho.projection = ENG_PROJECTION_ORTHOGRAPHIC;
        ortho.ortho_size = 1;
        engSetComponent(world, camera, cC, &ortho, sizeof ortho);
        picture();
        const unsigned char* top = &px[(4 * 32 + 16) * 4];
        const unsigned char* inside = &px[(10 * 32 + 16) * 4];
        check(top[0] == 0 && top[2] > 40 && inside[0] > 60, "orthographic: ortho_size is half the height");
        engSetComponent(world, camera, cC, &cam, sizeof cam);
    }
    writeTexture(dir / "red.ctex", 0, 255, 0);
    host.fileChanged(dir / "red.ctex");
    picture();
    check(c[1] > c[0] + 20 && c[1] > c[2] + 20, "its texture's file changed: told in the packet, drawn green");
    check(released, "every acquire released within its frame");
    driver.destroy();
    check(host.held() == 0, "the renderer destroyed: nothing held");

    engDestroyWorld(world);
    engDestroyEngine(engine);
    std::error_code ec;
    std::filesystem::remove_all(dir, ec);
    std::printf(g_failures ? "\nFAILED: %d\n" : "\nall passed\n", g_failures);
    return g_failures ? 1 : 0;
}
