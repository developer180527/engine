// The engine's side of the renderer contract, end to end (WO-099): a cooked
// mesh loaded the engine's way (engLoadMesh), its bytes served by
// RendererHost, the primary camera made a view by RendererDriver, and
// forward-bgfx drawing it, read back through `capture`. No GPU device: 77.
#include "capi/eng_internal.h"
#include "components/colour_grading.h"
#include "render/asset_registry.h"
#include "render/bgfx_renderer_provider.h"
#include "render/null_renderer_provider.h"
#include "render/mesh.h"
#include "render/primitive_library.h"
#include "render/vertex.h"
#include "render/skinned_vertex.h"
#include "animation/skeleton_registry.h"
#include "animation/skin_palette.h"
#include "components/skinned_mesh.h"
#include "runtime/renderer_driver.h"
#include "runtime/camera_util.h"
#include "runtime/renderer_host.h"
#include "runtime/runtime.h"
#include "runtime/services/asset_service.h"

#include <assetlib/mesh_asset.h>
#include <assetlib/texture_asset.h>
#include <eng/eng_assets.h>
#include <eng/eng_components.h>
#include <eng/eng_engine.h>
#include <eng/eng_world.h>
#if ENGINE_WITH_GAME_UI
#include <iterator>
#include <libgui.h>
#endif

#include <algorithm>
#include <cstdio>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <fstream>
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

// A cube skinned to one bone, every vertex on it.
void writeSkinnedCube(const std::filesystem::path& p) {
    std::vector<Vertex> v;
    std::vector<uint32_t> idx;
    PrimitiveLibrary::cubeGeometry(v, idx);
    std::vector<SkinnedVertex> sv(v.size());
    for (size_t i = 0; i < v.size(); ++i) {
        std::memcpy(sv[i].position, v[i].position, sizeof sv[i].position);
        std::memcpy(sv[i].normal, v[i].normal, sizeof sv[i].normal);
        std::memcpy(sv[i].tangent, v[i].tangent, sizeof sv[i].tangent);
        std::memcpy(sv[i].uv, v[i].uv, sizeof sv[i].uv);
        sv[i].weights[0] = 1;
    }
    assetlib::MeshAsset m;
    m.header.version = 7;
    m.header.vertexFlags = SkinnedVertex::kVertexFlags;
    m.header.vertexStride = sizeof(SkinnedVertex);
    m.header.vertexCount = uint32_t(sv.size());
    m.header.indexCount = uint32_t(idx.size());
    m.header.submeshCount = 1;
    m.header.materialCount = 1;
    m.header.boneCount = 1;
    for (int i = 0; i < 3; ++i) { m.header.boundsMin[i] = -1; m.header.boundsMax[i] = 1; }
    m.vertexData.assign(reinterpret_cast<const uint8_t*>(sv.data()), reinterpret_cast<const uint8_t*>(sv.data() + sv.size()));
    m.indexData.assign(reinterpret_cast<const uint8_t*>(idx.data()),
                       reinterpret_cast<const uint8_t*>(idx.data() + idx.size()));
    assetlib::MeshSubmesh sub;
    sub.indexCount = m.header.indexCount;
    m.submeshes.push_back(sub);
    m.materials.push_back(assetlib::CookedMaterial{});
    assetlib::CookedBone bone{};
    std::snprintf(bone.name, sizeof bone.name, "root");
    bone.parentIndex = -1;
    bone.bindRotation[3] = 1;
    for (int i = 0; i < 3; ++i) bone.bindScale[i] = 1;
    for (int i = 0; i < 4; ++i) bone.inverseBindMatrix[i * 5] = bone.localBindMatrix[i * 5] = 1;
    m.bones.push_back(bone);
    assetlib::saveMesh(m, p);
}

// A 2x2x2 .cube sending every colour to one.
void writeLut(const std::filesystem::path& p, const char* rgb, const char* domain = "0 0 0") {
    std::ofstream f(p);
    f << "LUT_3D_SIZE 2\nDOMAIN_MIN " << domain << "\n";
    for (int i = 0; i < 8; ++i) f << rgb << "\n";
}

}  // namespace

// A renderer with windows and HDR whose display shows no extended range: the
// null renderer, its windows offscreen surfaces, its HDR windows refused.
namespace fake {
EngRendererProvider table;
int hdrAsked = 0, sdrMade = 0;
bool refusedLast = false;
EngResult createSurface(void* self, const EngSurfaceDesc* d, EngSurface* out) {
    refusedLast = false;
    if (d->flags & ENG_SURFACE_F_HDR) {
        ++hdrAsked;
        refusedLast = true;
        *out = 0;
        return ENG_ERROR_UNSUPPORTED;
    }
    EngSurfaceDesc o = *d;
    o.kind = ENG_SURFACE_OFFSCREEN;
    o.native_window = o.native_display = nullptr;
    const EngResult r = engRendererNoneProvider()->create_surface(self, &o, out);
    sdrMade += r == ENG_OK;
    return r;
}
uint32_t lastError(void* self, char* buf, uint32_t size) {
    if (!refusedLast) return engRendererNoneProvider()->last_error(self, buf, size);
    const char* why = "create_surface: HDR: the display shows no extended range";
    const uint32_t n = uint32_t(std::strlen(why));
    if (buf && size) std::snprintf(buf, size, "%s", why);
    return n;
}
const EngRendererProvider* provider(EngRendererCaps caps) {
    table = *engRendererNoneProvider();
    table.caps |= caps;
    table.create_surface = createSurface;
    table.last_error = lastError;
    return &table;
}
}  // namespace fake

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
    {   // A refused packet's reloaded assets are told again (untake).
        RendererHost h{RendererHost::Sources{}};
        const EngAsset a = ENG_ASSET(ENG_ASSET_KIND_TEXTURE, 3), b = ENG_ASSET(ENG_ASSET_KIND_MESH, 4);
        h.reloaded(a);
        check(h.take().size() == 1, "a reloaded asset is taken into the packet");
        h.untake();
        h.reloaded(b);
        h.reloaded(a);
        const std::vector<EngAsset>& again = h.take();
        check(again.size() == 2 && std::count(again.begin(), again.end(), a) == 1 &&
                  std::count(again.begin(), again.end(), b) == 1,
              "the packet refused: told again next frame, once");
        check(h.take().empty(), "and taken once");
    }
    std::printf("the game's window, HDR or SDR (contract 6)\n");
    {
        RendererHost fh{RendererHost::Sources{}};
        int window = 0;
        for (EngRendererCaps caps : {EngRendererCaps(ENG_RENDERER_CAP_WINDOW | ENG_RENDERER_CAP_HDR_OUTPUT),
                                     EngRendererCaps(ENG_RENDERER_CAP_WINDOW)}) {
            RendererDriver d;
            std::string why, note;
            bool hdr = true;
            fake::hdrAsked = fake::sdrMade = 0;
            const bool made = d.create(fake::provider(caps), world, fh, "", why);
            const EngSurface s = made ? d.createGameWindow(&window, nullptr, 64, 32, true, hdr, note, why) : 0;
            if (caps & ENG_RENDERER_CAP_HDR_OUTPUT)
                check(s && !hdr && fake::hdrAsked == 1 && fake::sdrMade == 1 && note.find("extended range") != std::string::npos,
                      "HDR asked and refused (UNSUPPORTED): the SDR window, and why");
            else
                check(s && !hdr && fake::hdrAsked == 0 && fake::sdrMade == 1 && note.find("no HDR windows") != std::string::npos,
                      "HDR asked of a renderer without CAP_HDR_OUTPUT: never asked of it, the SDR window, and why");
            std::printf("    note: %s\n", note.c_str());
            d.destroy();
        }
        RendererDriver d;
        std::string why, note;
        bool hdr = true;
        fake::hdrAsked = fake::sdrMade = 0;
        const bool made = d.create(fake::provider(ENG_RENDERER_CAP_WINDOW | ENG_RENDERER_CAP_HDR_OUTPUT), world, fh, "", why);
        check(made && d.createGameWindow(&window, nullptr, 64, 32, false, hdr, note, why) && !hdr && note.empty() &&
                  fake::hdrAsked == 0,
              "SDR asked: SDR, HDR never asked of the renderer");
        d.destroy();
    }
    const std::filesystem::path dir = std::filesystem::temp_directory_path() / "eng_renderer_driver_test";
    std::filesystem::create_directories(dir);
    writeTexture(dir / "red.ctex", 255, 0, 0);
    writeCube(dir / "cube.cmesh", "red.ctex");

    std::printf("the engine's meshes, on the CPU\n");
    // No device yet: the engine keeps the mesh without buffers of its own,
    // and the renderer made below draws it from its bytes.
    uint32_t mesh = 0, cubePrimitive = 0;
    check(engLoadMesh(world, (dir / "cube.cmesh").string().c_str(), &mesh) == ENG_OK && mesh,
          "a cooked mesh loaded the engine's way, with no device");
    auto cpuOnly = [&](uint32_t id) {
        const Mesh* m = rt->ctx().assets.meshRecord(MeshHandle{id});
        return m && !m->vbh.valid() && !m->ibh.valid() && m->indexCount == 36 && m->boundsMax.x == 1.0f &&
               !m->sourcePath.empty();
    };
    check(cpuOnly(mesh), "no GPU buffers, its bounds, index count and file kept");

    RendererHost host(RendererHost::sourcesOf(*rt));
    std::string why;
    {   // Contract 9: a table whose UI limit disagrees with its caps is refused, by name.
        EngRendererProvider odd = *engRendererForwardBgfxProvider();
        odd.max_ui_count = (odd.caps & ENG_RENDERER_CAP_UI) ? 0 : 1;
        RendererDriver refused;
        check(!refused.create(&odd, world, host, "", why) && why.find("max_ui_count") != std::string::npos,
              "a table's UI limit at odds with CAP_UI: refused by name");
        odd = *engRendererForwardBgfxProvider();
        odd.reserved = 1;
        check(!refused.create(&odd, world, host, "", why) && why.find("reserved") != std::string::npos,
              "its reserved word set: refused");
    }
    RendererDriver driver;
    if (!driver.create(engRendererForwardBgfxProvider(), world, host, "", why)) {
        std::printf("skip: %s\n", why.c_str());
        engDestroyWorld(world);
        engDestroyEngine(engine);
        return g_failures ? 1 : 77;
    }
    {   // With a device, a renderer behind the contract turns the engine's uploads off.
        rt->assetService().setUploads(false);
        writeCube(dir / "cube2.cmesh", "red.ctex");
        uint32_t second = 0;
        check(engLoadMesh(world, (dir / "cube2.cmesh").string().c_str(), &second) == ENG_OK && cpuOnly(second),
              "a device, and uploads off: the same, no buffers of the engine's");
    }
    std::printf("the engine's host\n");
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
    std::filesystem::path projectRoot = rt->project().projectRoot;
    auto picture = [&](const EngUiDrawList* uis = nullptr, uint32_t uiCount = 0) {
        for (int n = 0; n < 20; ++n) {
            EngRenderView v;
            PrimaryCameraFinder finder;   // per call: the sim world may be a new one
            if (!RendererDriver::primaryView(finder, rt->simWorld(), s, rt->luts(), projectRoot, &host, v)) {
                framesOk = false;
                return false;
            }
            v.exposure *= 0.1f;   // the white light's lit face under 255
            RendererDriver::Frame f;
            f.index = ++index;
            f.uis = uis;
            f.uiCount = uiCount;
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
    {   // A camera's clear colour is sRGB-encoded; the view's is linear
        // (BUG-0300: copied as it was, 0.1 grey showed as about 0.35).
        EngCamera grey{};
        engGetComponent(world, camera, cC, &grey, sizeof grey);
        grey.clear_color[0] = grey.clear_color[1] = 0.1f;
        grey.clear_color[2] = 0.5f;
        grey.clear_color[3] = 0.75f;
        engSetComponent(world, camera, cC, &grey, sizeof grey);
        PrimaryCameraFinder finder;
        EngRenderView v;
        const bool found = RendererDriver::primaryView(finder, rt->simWorld(), s, rt->luts(), projectRoot, &host, v);
        auto near = [](float a, float b) { return std::fabs(a - b) < 1e-4f; };
        check(found && near(v.clear_color[0], 0.0100228f) && near(v.clear_color[1], 0.0100228f) &&
                  near(v.clear_color[2], 0.2140411f) && v.clear_color[3] == 0.75f,
              "the camera's clear colour decoded to linear for the view, alpha as it is");
        engSetComponent(world, camera, cC, &cam, sizeof cam);
    }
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
    {   // A material made in code has no file: the host makes its .material bytes.
        EngMaterialDesc md{};
        md.struct_size = sizeof md;
        md.base_color = {0, 0, 1};
        md.roughness = 0.7f;
        uint32_t blue = 0;
        check(engCreateMaterial(world, &md, &blue) == ENG_OK && blue, "a material made in code");
        mr.material_override = blue;
        engSetComponent(world, cube, cM, &mr, sizeof mr);
        picture();
        check(c[2] > c[0] + 20 && c[2] > c[1] + 20, "as an override, through the host's bytes: blue");
        mr.material_override = 0;
        engSetComponent(world, cube, cM, &mr, sizeof mr);
    }
    {   // A pose (contract 4): the sim world's SkinnedMesh and palette, as the
        // animator leaves them, served by the host to the renderer.
        std::printf("poses\n");
        writeSkinnedCube(dir / "zombie.cmesh");
        uint32_t zombieMesh = 0;
        check(engLoadMesh(world, (dir / "zombie.cmesh").string().c_str(), &zombieMesh) == ENG_OK && zombieMesh,
              "a skinned mesh loaded the engine's way");
        engRemoveComponent(world, cube, cM);   // the cube out of the way
        EngEntity zombie = 0;
        engCreateEntity(world, "zombie", &zombie);
        EngTransform zt{};
        zt.rotation.w = 1;
        zt.scale = {0.5f, 0.5f, 0.5f};
        engAddComponent(world, zombie, cT, &zt, sizeof zt);
        EngMeshRenderer zmr{zombieMesh, 0};
        engAddComponent(world, zombie, cM, &zmr, sizeof zmr);
        Skeleton skel;
        skel.bones.resize(1);
        const SkeletonHandle sh = rt->ctx().skeletons->add(std::move(skel));
        auto& pool = anim::skinPalettes();
        SkinnedMesh sm;
        sm.skeleton = sh;
        sm.paletteSlot = pool.acquire(1);
        float* palette = pool.at(sm.paletteSlot);
        const float moved[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 3, 0, 0, 1};   // bone 0, three units along x
        std::memcpy(palette, moved, sizeof moved);
        sm.hasSkinMatrices = true;
        flecs::entity(rt->simWorld(), flecs::entity_t(zombie)).set<SkinnedMesh>(sm);
        const unsigned char* right = &px[(16 * 32 + 29) * 4];
        auto lit = [](const unsigned char* q) { return q[1] > 20 || q[0] > 20; };   // not the blue clear
        picture();
        check(!lit(c) && lit(right), "its pose, from the engine's palette: moved right");
        const float* m = nullptr;
        uint32_t n = 0;
        check(host.table()->get_pose(host.table()->user, zombie, &m, &n) == ENG_ERROR_REFUSED && !m && !n,
              "get_pose outside extract: REFUSED");
        sm.hasSkinMatrices = false;
        flecs::entity(rt->simWorld(), flecs::entity_t(zombie)).set<SkinnedMesh>(sm);
        picture();
        check(lit(c) && !lit(right), "no pose written yet: its bind pose, at the centre");
        engDestroyEntity(world, zombie);
        pool.release(sm.paletteSlot);
        rt->ctx().skeletons->remove(sh);
        engAddComponent(world, cube, cM, &mr, sizeof mr);
    }
    {   // The camera's grade: a LUT inside the project (here the test's folder),
        // found through the host and applied by the renderer.
        projectRoot = dir;
        writeLut(dir / "blue.cube", "0 0 1");
        ColourGrading g;
        g.lutPath = "blue.cube";
        flecs::entity(rt->simWorld(), camera).set<ColourGrading>(g);
        picture();
        check(c[0] < 10 && c[1] < 10 && c[2] > 40, "the camera's grading LUT, handed on and applied: all blue");
        writeLut(dir / "blue.cube", "1 0 0");
        host.fileChanged(dir / "blue.cube");
        picture();
        check(c[0] > 40 && c[1] < 10 && c[2] < 10, "its file changed: graded red");
        writeLut(dir / "linear.cube", "0 1 0", "-0.05 -0.05 -0.05");
        g.lutPath = "linear.cube";
        flecs::entity(rt->simWorld(), camera).set<ColourGrading>(g);
        picture();
        check(c[1] > c[0] + 20 && c[1] > c[2] + 20, "a LUT built for scene-linear input: refused, drawn ungraded");
        flecs::entity(rt->simWorld(), camera).remove<ColourGrading>();
    }
#if ENGINE_WITH_GAME_UI
    {   // A game's UI (contract 3): a libgui frame handed on as a draw list, drawn
        // over the surface after its view.
        std::printf("UI\n");
        check((driver.provider()->caps & ENG_RENDERER_CAP_UI) != 0, "forward-bgfx draws UI");
        std::ifstream ff(LIBGUI_FONT_PATH, std::ios::binary);
        const std::vector<uint8_t> font((std::istreambuf_iterator<char>(ff)), std::istreambuf_iterator<char>());
        // Lists built here name their UI past the driver's own ids (from 1),
        // which a UI handed to submitUi gets: each UI its own atlas.
        constexpr uint32_t kOwnUi = 1u << 30;
        LibguiUi* ui = font.empty() ? nullptr : libgui_ui_new(font.data(), font.size());
        check(ui && RendererDriver::prepareUi(ui), "a libgui UI, made ready");
        const uint8_t green[4 * 4] = {0, 255, 0, 255, 0, 255, 0, 255, 0, 255, 0, 255, 0, 255, 0, 255};
        uint64_t image = driver.createUiImage(2, 2, green);
        check(image != 0 && driver.createUiImage(0, 2, green) == 0, "an image; one of no size refused");
        // A red square over the top-left quarter, the image over the top-right,
        // a glyph in the bottom half (the atlas).
        struct Paint {
            uint64_t image;
            static void paint(LibguiPainter* p, LibguiRect, void* user) {
                libgui_painter_rect(p, LibguiRect{0, 0, 16, 16}, LibguiColor{1, 0, 0, 1}, 0.0f);
                libgui_painter_image_tinted(p, LibguiRect{16, 0, 16, 16}, static_cast<Paint*>(user)->image, 0, 0, 1, 1,
                                            0.0f, LibguiColor{1, 1, 1, 1});
                libgui_painter_text(p, 2, 16, 16, LibguiColor{1, 1, 1, 1}, "M");
            }
        } paint{image};
        auto build = [&]() {
            libgui_begin_frame(ui, 32, 32, 1.0f, 1.0f / 60.0f);
            LibguiLayout l{};
            l.width = {LIBGUI_SIZE_FIXED, 32.0f};
            l.height = {LIBGUI_SIZE_FIXED, 32.0f};
            libgui_add_leaf(ui, libgui_id_from_name("hud"), l, 0, LibguiPaintFn{Paint::paint, nullptr, &paint});
            libgui_end_frame(ui);
        };
        EngUiDrawList list{};
        if (ui) {
            build();
            check(RendererDriver::uiDrawList(ui, s, kOwnUi, list) && list.chunk_count && list.atlas_page_count,
                  "its frame as a draw list: chunks, an atlas");
        }
        const unsigned char* tl = &px[(4 * 32 + 4) * 4];
        const unsigned char* tr = &px[(4 * 32 + 27) * 4];
        auto red = [](const unsigned char* q) { return q[0] > 200 && q[1] < 40 && q[2] < 40; };
        auto isGreen = [](const unsigned char* q) { return q[1] > 200 && q[0] < 40 && q[2] < 40; };
        auto glyph = [&]() {   // a white pixel somewhere in the M's box
            for (int y = 18; y < 31; ++y)
                for (int x = 2; x < 14; ++x) {
                    const unsigned char* q = &px[(y * 32 + x) * 4];
                    if (q[0] > 150 && q[1] > 150 && q[2] > 150) return true;
                }
            return false;
        };
        picture();
        const unsigned char before[3] = {c[0], c[1], c[2]};
        check(picture(&list, 1) && red(tl) && isGreen(tr), "over the view: the red square, the image");
        check(glyph(), "the glyph, from the atlas page handed on");
        // Frames without it, then listed again: its atlas kept, the glyph drawn.
        picture();
        check(picture(&list, 1) && glyph(), "listed again after frames without it: the glyph again");

        {   // Contract 8: a UI drawn in some frames and not others (a panel
            // redrawn when it changes) keeps its atlas, uploaded once; it goes
            // when the UI ends, named in the next packet the renderer takes.
            LibguiUi* panel = libgui_ui_new(font.data(), font.size());
            check(panel && RendererDriver::prepareUi(panel), "a UI drawn now and then");
            auto step = [&](bool drawn, EngSurface viewed) {
                if (drawn) {
                    libgui_begin_frame(panel, 32, 32, 1.0f, 1.0f / 60.0f);
                    LibguiLayout l{};
                    l.width = {LIBGUI_SIZE_FIXED, 32.0f};
                    l.height = {LIBGUI_SIZE_FIXED, 32.0f};
                    libgui_add_leaf(panel, libgui_id_from_name("hud"), l, 0, LibguiPaintFn{Paint::paint, nullptr, &paint});
                    libgui_end_frame(panel);
                    driver.submitUi(panel, s);
                }
                EngRenderView v;
                PrimaryCameraFinder finder;
                if (!RendererDriver::primaryView(finder, rt->simWorld(), s, rt->luts(), projectRoot, &host, v)) return false;
                v.surface = viewed;
                RendererDriver::Frame f;
                f.index = ++index;
                bool presented = false;
                return driver.frame(&v, 1, f, presented, why) == ENG_OK;
            };
            const ForwardBgfxUiAtlases before = forwardBgfxUiAtlases(driver.self());
            bool ok = panel && step(true, s);
            const ForwardBgfxUiAtlases first = forwardBgfxUiAtlases(driver.self());
            check(ok && first.kept == before.kept + 1 && first.uploads > before.uploads, "drawn: its atlas made");
            for (int n = 1; ok && n < 12; ++n) ok = step(n % 2 == 0, s);
            const ForwardBgfxUiAtlases later = forwardBgfxUiAtlases(driver.self());
            if (later.uploads != first.uploads)
                std::printf("  %llu more pages uploaded\n", (unsigned long long)(later.uploads - first.uploads));
            check(ok && later.kept == first.kept && later.uploads == first.uploads,
                  "drawn every other frame for 12: kept, never uploaded again");
            driver.forgetUi(panel);
            // A refused frame never took the packet: the end is told again.
            const EngSurface dead = driver.createOffscreen(8, 8, why);
            driver.destroySurface(dead);
            check(!step(false, dead) && forwardBgfxUiAtlases(driver.self()).kept == first.kept,
                  "ended, and the next frame refused (a destroyed surface): its atlas still kept");
            check(step(false, s) && forwardBgfxUiAtlases(driver.self()).kept == before.kept,
                  "the frame after: the end taken, its atlas gone");
            check(step(false, s) && forwardBgfxUiAtlases(driver.self()).kept == before.kept,
                  "and told once: nothing more goes");
            libgui_ui_free(panel);
            // Another UI: an atlas of its own, uploaded for it.
            LibguiUi* again = libgui_ui_new(font.data(), font.size());
            check(again && RendererDriver::prepareUi(again), "another UI");
            panel = again;
            check(step(true, s) && forwardBgfxUiAtlases(driver.self()).kept == before.kept + 1 &&
                      forwardBgfxUiAtlases(driver.self()).uploads > later.uploads,
                  "drawn: its own atlas, uploaded");
            driver.forgetUi(again);
            check(step(false, s) && forwardBgfxUiAtlases(driver.self()).kept == before.kept, "ended: gone");
            libgui_ui_free(again);
        }
        check(c[0] == before[0] && c[1] == before[1] && c[2] == before[2] && c[1] > 40,
              "the scene still under it, where the UI draws nothing");

        {   // The packet's arrays live during extract only: zeroed before present,
            // the UI is still drawn.
            std::vector<uint8_t> verts(static_cast<const uint8_t*>(list.vertices),
                                       static_cast<const uint8_t*>(list.vertices) + size_t(list.vertex_count) *
                                                                                      list.vertex_stride);
            std::vector<uint32_t> idx(list.indices, list.indices + list.index_count);
            std::vector<EngUiBatch> bat(list.batches, list.batches + list.batch_count);
            std::vector<EngUiChunk> chk(list.chunks, list.chunks + list.chunk_count);
            EngUiDrawList copy = list;
            copy.vertices = verts.data();
            copy.indices = idx.data();
            copy.batches = bat.data();
            copy.chunks = chk.data();
            const EngRendererProvider* P = driver.provider();
            const EngUiTexture img{image, green, 2, 2};
            bool got = false;
            for (int n = 0; n < 20 && !got; ++n) {
                verts.assign(static_cast<const uint8_t*>(list.vertices),
                             static_cast<const uint8_t*>(list.vertices) + verts.size());
                idx.assign(list.indices, list.indices + list.index_count);
                EngRenderView v;
                PrimaryCameraFinder finder;   // per call: the sim world may be a new one
                RendererDriver::primaryView(finder, rt->simWorld(), s, rt->luts(), projectRoot, &host, v);
                EngFramePacket pk{};
                pk.struct_size = sizeof pk;
                pk.frame_index = ++index;
                pk.view_count = 1;
                pk.views = &v;
                pk.uis = &copy;
                pk.ui_count = 1;
                pk.ui_images = &img;
                pk.ui_image_count = 1;
                if (P->extract(driver.self(), &pk) != ENG_OK) break;
                std::fill(verts.begin(), verts.end(), uint8_t(0));
                std::fill(idx.begin(), idx.end(), 0u);
                if (P->present(driver.self(), nullptr) != ENG_OK) break;
                uint64_t size = px.size();
                got = n >= 6 && cap->read_pixels(driver.self(), s, px.data(), &size) == ENG_OK;
            }
            check(got && red(tl), "its arrays zeroed after extract: drawn from what extract took");
        }
        driver.destroyUiImage(image);
        picture(&list, 1);
        check(red(tl) && !isGreen(tr), "the image destroyed: no longer listed, not drawn");

        EngUiDrawList wrong = list;
        wrong.libgui_contract += 1;
        picture(&wrong, 1);
        check(!red(tl), "a list from another libgui render contract: not drawn");

        // Over a surface no view drew: over black.
        const EngSurface bare = driver.createOffscreen(32, 32, why);
        EngUiDrawList onBare = list;
        onBare.surface = bare;
        std::vector<unsigned char> bp(32 * 32 * 4, 7);
        for (int n = 0; n < 3; ++n) {   // a frame drawn there first: the camera's blue
            EngRenderView v;
            PrimaryCameraFinder finder;   // per call: the sim world may be a new one
            RendererDriver::primaryView(finder, rt->simWorld(), bare, rt->luts(), projectRoot, &host, v);
            RendererDriver::Frame f;
            f.index = ++index;
            bool presented = false;
            driver.frame(&v, 1, f, presented, why);
        }
        bool got = false;
        for (int n = 0; n < 20 && !got; ++n) {
            RendererDriver::Frame f;
            f.index = ++index;
            f.uis = &onBare;
            f.uiCount = 1;
            bool presented = false;
            if (driver.frame(nullptr, 0, f, presented, why) != ENG_OK) break;
            uint64_t size = bp.size();
            got = n >= 6 && cap && cap->read_pixels(driver.self(), bare, bp.data(), &size) == ENG_OK;
        }
        const unsigned char* bottomRight = &bp[(30 * 32 + 30) * 4];
        check(got && red(&bp[(4 * 32 + 4) * 4]) && bottomRight[0] == 0 && bottomRight[1] == 0 && bottomRight[2] == 0,
              "a surface with no view this frame: the UI over black, not the last frame");

        {   // A surface's picture in a UI (contract 7): the editor's scene and
            // game views. An editor viewport cleared to a colour by its view,
            // shown in the top-right square of the UI over `bare`.
            std::printf("surface images\n");
            const EngSurface shown = driver.createEditorViewport(32, 32, why);
            const uint64_t id = driver.surfaceImage(shown);
            check(shown && id && driver.surfaceImage(shown) == id, "an editor viewport, shown: the same id each time");
            check(driver.surfaceImage(s) != id && driver.surfaceImage(s) == driver.surfaceImage(s),
                  "another surface: another id");
            driver.forgetSurfaceImage(s);
            paint.image = id;
            build();
            EngUiDrawList shows{};
            check(RendererDriver::uiDrawList(ui, bare, kOwnUi, shows), "a UI showing it, over the bare surface");
            EngRenderView cleared{};
            cleared.surface = shown;
            cleared.flags = ENG_VIEW_F_CLEAR;
            for (int i = 0; i < 16; ++i) cleared.view[i] = (i % 5 == 0) ? 1.0f : 0.0f;
            cleared.projection = ENG_PROJECTION_PERSPECTIVE;
            cleared.fov_y_degrees = 60;
            cleared.near_plane = 0.1f;
            cleared.far_plane = 0.2f;   // nothing of the world in so thin a slice
            cleared.exposure = 1;
            cleared.tone_mapper = ENG_TONE_MAPPER_NONE;
            auto show = [&](const float rgb[3], bool viewed) {
                for (int i = 0; i < 3; ++i) cleared.clear_color[i] = rgb[i];
                cleared.clear_color[3] = 1;
                bool got = false;
                for (int n = 0; n < 20 && !got; ++n) {
                    RendererDriver::Frame f;
                    f.index = ++index;
                    f.uis = &shows;
                    f.uiCount = 1;
                    bool presented = false;
                    if (driver.frame(viewed ? &cleared : nullptr, viewed ? 1 : 0, f, presented, why) != ENG_OK) {
                        std::printf("  (%s)\n", why.c_str());
                        return false;
                    }
                    uint64_t size = bp.size();
                    got = n >= 6 && cap->read_pixels(driver.self(), bare, bp.data(), &size) == ENG_OK;
                }
                return got;
            };
            const unsigned char* shownAt = &bp[(4 * 32 + 27) * 4];
            const float r[3] = {1, 0, 0}, g[3] = {0, 1, 0};
            check(show(g, true) && isGreen(shownAt), "its view clears it green: the UI shows green");
            check(show(r, true) && red(shownAt), "red: the UI shows red");
            check(show(g, false) && red(shownAt), "no view of it: its last picture, red");
            driver.resize(shown, 24, 24);
            check(show(g, false) && shownAt[0] < 10 && shownAt[1] < 10 && shownAt[2] < 10,
                  "resized, and not drawn since: black");
            {   // The frame that first draws it shows it: the read asked for
                // before that frame copies that frame's picture.
                auto once = [&](bool viewed) {
                    RendererDriver::Frame f;
                    f.index = ++index;
                    f.uis = &shows;
                    f.uiCount = 1;
                    bool presented = false;
                    return driver.frame(viewed ? &cleared : nullptr, viewed ? 1 : 0, f, presented, why) == ENG_OK;
                };
                driver.resize(shown, 32, 32);
                bool ok = once(false);
                uint64_t size = bp.size();
                ok = ok && cap->read_pixels(driver.self(), bare, bp.data(), &size) == ENG_NOT_READY;
                for (int i = 0; i < 3; ++i) cleared.clear_color[i] = g[i];
                ok = ok && once(true);
                EngResult got = ENG_NOT_READY;
                for (int n = 0; n < 20 && ok && got == ENG_NOT_READY; ++n) {
                    ok = once(false);
                    size = bp.size();
                    got = cap->read_pixels(driver.self(), bare, bp.data(), &size);
                }
                check(ok && got == ENG_OK && isGreen(shownAt),
                      "the frame that first draws it: green that frame, not black until the next");
            }
            check(show(g, true) && isGreen(shownAt), "drawn at its new size: green");
            {   // A UI over the shown surface (a game's over the Game View),
                // listed after the one showing it: drawn first, so it is in
                // the picture this frame. Red over all of it.
                LibguiUi* over = libgui_ui_new(font.data(), font.size());
                check(over && RendererDriver::prepareUi(over), "a second UI, over the shown surface");
                struct Red {
                    static void paint(LibguiPainter* p, LibguiRect, void*) {
                        libgui_painter_rect(p, LibguiRect{0, 0, 32, 32}, LibguiColor{1, 0, 0, 1}, 0.0f);
                    }
                };
                EngUiDrawList lists[2] = {};
                bool got = false;
                for (int n = 0; over && n < 20 && !got; ++n) {
                    // Each frame afresh: libgui's arrays live until the next begin_frame.
                    build();
                    libgui_begin_frame(over, 32, 32, 1.0f, 1.0f / 60.0f);
                    LibguiLayout l{};
                    l.width = {LIBGUI_SIZE_FIXED, 32.0f};
                    l.height = {LIBGUI_SIZE_FIXED, 32.0f};
                    libgui_add_leaf(over, libgui_id_from_name("red"), l, 0, LibguiPaintFn{Red::paint, nullptr, nullptr});
                    libgui_end_frame(over);
                    RendererDriver::uiDrawList(ui, bare, kOwnUi, lists[0]);
                    RendererDriver::uiDrawList(over, shown, kOwnUi + 1, lists[1]);
                    RendererDriver::Frame f;
                    f.index = ++index;
                    f.uis = lists;
                    f.uiCount = 2;
                    bool presented = false;
                    if (driver.frame(&cleared, 1, f, presented, why) != ENG_OK) break;
                    uint64_t size = bp.size();
                    got = n >= 6 && cap->read_pixels(driver.self(), bare, bp.data(), &size) == ENG_OK;
                }
                check(got && red(shownAt), "a UI over the shown surface, listed after: in its picture that frame");
                if (over) libgui_ui_free(over);
            }
            // A UI drawing over the surface it shows: refused.
            EngUiDrawList over = shows;
            over.surface = shown;
            RendererDriver::Frame f;
            f.index = ++index;
            f.uis = &over;
            f.uiCount = 1;
            bool presented = false;
            check(driver.frame(nullptr, 0, f, presented, why) == ENG_ERROR_INVALID_ARGUMENT &&
                      why.find("draws over") != std::string::npos,
                  "a UI over the surface it shows: refused by name");
            driver.destroySurface(shown);
            check(show(g, false) && !isGreen(shownAt) && !red(shownAt), "destroyed: no longer listed, not drawn");
            paint.image = 0;
        }

        // Refused by name: an index past its chunk.
        std::vector<uint32_t> idx(list.indices, list.indices + list.index_count);
        idx[0] = list.chunks[0].vertex_count;
        EngUiDrawList bad = list;
        bad.indices = idx.data();
        RendererDriver::Frame f;
        f.index = ++index;
        f.uis = &bad;
        f.uiCount = 1;
        bool presented = false;
        check(driver.frame(nullptr, 0, f, presented, why) == ENG_ERROR_INVALID_ARGUMENT &&
                  why.find("index past") != std::string::npos,
              "an index past its chunk's vertices: refused by name");
        driver.destroySurface(bare);
        if (ui) libgui_ui_free(ui);
    }
#endif
    {   // Every load, uploads off: nothing in the renderer's device is the engine's,
        // and what is loaded can be let go.
        writeTexture(dir / "blue.ctex", 0, 0, 255);
        writeCube(dir / "cube3.cmesh", "blue.ctex");
        uint32_t tex = 0;
        check(engLoadTexture(world, (dir / "blue.ctex").string().c_str(), &tex) == ENG_OK && tex,
              "a texture loaded now, uploads off");
        const Texture* t = rt->ctx().textures.textureRecord(TextureHandle{tex});
        check(t && !t->handle.valid() && t->width == 2 && t->height == 2, "its size kept, no GPU texture");
        const std::string asyncMesh = (dir / "cube3.cmesh").string(), asyncTex = (dir / "green.ctex").string();
        writeTexture(dir / "green.ctex", 0, 255, 0);
        check(engRequestMesh(world, asyncMesh.c_str()) == ENG_OK && engRequestTexture(world, asyncTex.c_str()) == ENG_OK,
              "a mesh and a texture requested in the background");
        uint32_t am = 0, at = 0;
        for (int i = 0; i < 500 && (!am || !at); ++i) {
            engStepWithDelta(engine, 1.0 / 60.0, nullptr);
            engGetLoadedMesh(world, asyncMesh.c_str(), &am);
            engGetLoadedTexture(world, asyncTex.c_str(), &at);
        }
        check(am && cpuOnly(am), "the background mesh: no buffers of the engine's, its bounds and file kept");
        const Mesh* m3 = rt->ctx().assets.meshRecord(MeshHandle{am});
        const Material* mat = m3 ? rt->ctx().materials.getMaterial(m3->material) : nullptr;
        check(mat != nullptr, "its material made");
        const Texture* t2 = rt->ctx().textures.textureRecord(TextureHandle{at});
        check(at && t2 && !t2->handle.valid() && t2->width == 2, "the background texture: its size, no GPU texture");
        EngAssetCounts before = ENG_INIT(EngAssetCounts), after = ENG_INIT(EngAssetCounts);
        engGetAssetCounts(world, &before);
        // The one loaded now is the cache's, kept until a budget evicts it
        // (AssetService::unloadTexture); the background one goes.
        check(engUnloadTexture(world, tex) == ENG_OK && engUnloadTexture(world, at) == ENG_OK, "the textures let go");
        uint32_t second3 = 0;
        check(engLoadMesh(world, asyncMesh.c_str(), &second3) == ENG_OK && second3 == am, "the loaded mesh shared");
        check(engUnloadMesh(world, second3) == ENG_OK && engUnloadMesh(world, am) == ENG_OK, "and let go by both");
        engGetAssetCounts(world, &after);
        check(after.textures + 1 == before.textures && after.meshes + 1 == before.meshes,
              "the mesh and the texture gone from the registries");
    }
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
