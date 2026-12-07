#pragma once
// ── EditorSession — the editor without its UI (WO-105) ──────────────────────
// What every editor front end does the same: boot the providers and plugins,
// open a project and its scene, save it, Play, Pause and Stop, decide when a
// frame is drawn (WO-061) and at what rate, keep the scene's render target the
// size of its view, and tick the world. The ImGui editor (editor_app.h) and the
// libgui editor (WO-105, DR-0045) each draw their panels over one of these, so
// the two cannot drift in what a button does, only in how it looks.
//
// No GUI toolkit here: a front end tells the session what its UI is doing
// (UiActivity) and which of its windows has focus; the session never asks.
// Header-only, like the rest of the editor; a test drives it headless
// (editor_session_test).
#include "assets/cookers/cook_service.h"
#include "capi/eng_internal.h"   // engInternalHostCModules: C kits at Play
#include "components/animator.h"
#include "components/demo_grid.h"
#include "components/name.h"
#include "components/spinner.h"
#include "components/transform_hierarchy.h"   // getWorldMatrix: Play from Selection
#include "components/mesh_renderer.h"        // Frame Selected: the mesh's bounds
#include "render/mesh.h"
#include "core/jobs/jobs.h"
#include "core/logger.h"
#include "editor/core/editor_commands.h"
#include "editor/core/layout.h"
#include "editor/core/nav_tools.h"
#include "editor/core/prefab_tools.h"
#include "editor/core/redraw.h"
#include "editor/core/shortcuts.h"
#include "editor/editor_prefs.h"
#include "editor/engine_context.h"
#include "editor/fly_camera.h"
#include "plugins/stock_plugins.h"
#include "project/project_context.h"
#include "render/view_math.h"
#include "runtime/camera_util.h"
#include "runtime/input/input.h"
#include "runtime/platform/window_ops.h"
#include "runtime/runtime.h"
#include "runtime/services/async_loader.h"
#include "runtime/services/lut_library.h"   // resolveDisplayTransform
#include "runtime/services/scene_assets_host.h"
#include "scene/scene_serializer.h"

#include <assetlib/asset_registry.h>

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <string_view>
#include <utility>

// What the front end's UI is doing this turn of the loop.
struct UiActivity {
    bool input = false;         // events waiting, or a key or button held
    bool textInput = false;     // a text field has the keyboard: a caret blinks
    bool profilerOpen = false;  // a panel that changes every frame is showing
};

class EditorSession {
public:
    EditorSession(EngineRuntime& rt, wsi::WindowHandle window) : m_rt(rt), m_window(window) {}
    EditorSession(const EditorSession&) = delete;
    EditorSession& operator=(const EditorSession&) = delete;

    // ── Boot ────────────────────────────────────────────────────────────────
    void setRegistry(assetlib::AssetRegistry* r) { m_assetLib = r; m_loader.setRegistry(r); }
    void setProjectRoot(const std::filesystem::path& root) { m_loader.setProjectRoot(root); }
    // The editor is the "real" cook provider (assets/cook_requests.h): an
    // uncooked asset the loader is asked for becomes a cook request here, with
    // a placeholder on screen until it lands (WO-018).
    void setCookService(CookService* cs) { m_cookService = cs; m_loader.setCookRequests(cs); }
    CookService* cookService() const { return m_cookService; }
    void requestAssetRefresh() { if (m_cookService) m_cookService->requestRefresh(); }

    // The providers, plugins and kits, as the game ships with them; then the
    // engine's own log detail becomes demand-driven. Before setProject.
    void init() {
        initShortcuts();
        if (m_window) InputSystem::get().init(m_window);
        auto& map = InputMap::get();
        map.bindAction("Jump", Key::Space);
        map.bindAxis("MoveForward", Key::W, Key::S);
        map.bindAxis("MoveRight", Key::D, Key::A);
        map.bindAxis("MoveUp", Key::E, Key::Q);
        map.bindAction("Interact", Key::F);
        map.bindAction("Sprint", Key::LeftShift);
        // Providers by NAME from the project's "providers" block (see
        // stock_plugins.h); the editor runs whatever the game ships with. A
        // name this build does not have is refused and logged by name, and the
        // editor opens without providers rather than with different ones.
        addProviders(m_rt);
        engInternalHostLua(&m_rt);   // `eng`, the C API, in scripts: before the scripting provider attaches
        m_rt.attachPlugins();
        // The project's C kits (eng_module.h) load at Play beside its C++
        // ones, through the C API (WO-094).
        engInternalHostCModules(&m_rt, nullptr, [this] { m_kitQuit = true; });
        // Armed AFTER init: boot is the stretch whose log matters most when a
        // project fails to load. From here engine categories record detail only
        // while the Internal Console is open (or pinned); warnings and errors
        // are never gated, and game-facing categories are untouched.
        elog::armDemandGating();
    }

    // Opens the project's scene: the JSON at once, its assets streaming in.
    void setProject(const ProjectContext& ctx) {
        m_projectRoot = ctx.projectRoot;
        std::string selName;
        EditorPrefs::load(m_projectRoot, m_cam, selName);   // the camera first: independent of the scene
        loadScene(ctx.lastScene, selName);
    }
    // The open scene again, as it is on disk.
    void reloadScene() { setProject(m_rt.ctx().project); }

    // ── The scene files ─────────────────────────────────────────────────────
    // Paths are relative to the project, as project.json's lastScene.
    std::string sceneRel() const { return relative(m_scenePath); }
    // Every scene in the project's assets, sorted.
    std::vector<std::string> sceneFiles() const {
        namespace fs = std::filesystem;
        std::vector<std::string> out;
        std::error_code ec;
        const fs::path root = m_rt.ctx().project.assetsRoot;
        for (fs::recursive_directory_iterator it(root, fs::directory_options::skip_permission_denied, ec), end;
             !ec && it != end; it.increment(ec))
            if (it->is_regular_file(ec) && it->path().extension() == ".scene") out.push_back(relative(it->path()));
        std::sort(out.begin(), out.end());
        return out;
    }
    // The scenes opened most recently that are still there, newest first.
    std::vector<std::string> recentScenes() const {
        std::vector<std::string> out;
        for (std::string& r : EditorPrefs::recentScenes(m_projectRoot))
            if (std::error_code ec; std::filesystem::is_regular_file(m_projectRoot / r, ec)) out.push_back(std::move(r));
        return out;
    }
    // Another scene in the editor. The open one is saved first, as quitting
    // saves it; Reload Scene is the way to drop its changes.
    bool openScene(const std::string& rel, std::string& error) {
        if (m_editor.simState != SimState::Editing) { error = "stop Play first"; return false; }
        if (std::error_code ec; !std::filesystem::is_regular_file(m_projectRoot / rel, ec)) {
            error = "no scene at " + rel;
            return false;
        }
        saveScene();
        loadScene(rel, {});
        return true;
    }
    // A new, empty scene beside the others (assets/scenes/<name>.scene), opened.
    bool newScene(const std::string& name, std::string& error) {
        std::string rel;
        if (!sceneFor(name, rel, error)) return false;
        if (m_editor.simState != SimState::Editing) { error = "stop Play first"; return false; }
        std::filesystem::create_directories((m_projectRoot / rel).parent_path());
        if (!(std::ofstream(m_projectRoot / rel) << "{\n  \"entities\": []\n}\n")) {
            error = "could not write " + rel;
            return false;
        }
        saveScene();
        loadScene(rel, {});
        LOG_SUCCESS("Project", "New scene %s", rel.c_str());
        return true;
    }
    // The open scene written to a new file, which becomes the open one.
    bool saveSceneAs(const std::string& name, std::string& error) {
        std::string rel;
        if (!sceneFor(name, rel, error)) return false;
        m_scenePath = m_projectRoot / rel;
        rememberScene(rel);
        saveScene();
        return true;
    }

    void saveScene() {
        if (m_scenePath.empty()) return;
        // Bodies that fit their mesh are saved at the mesh's size, so a host
        // without the mesh (a server) makes the same body (WO-124).
        m_rt.fitBodiesToMeshes(m_rt.ctx().ecs);
        const SceneAssets sa = sceneAssetsFor(m_rt.ctx().assetService, nullptr);
        SceneSerializer::save(m_scenePath, m_rt.ctx().ecs, m_rt.ctx().assets, m_assetLib, m_projectRoot, &sa);
        // Auto-cook: JSON → binary, so the runtime format is always in sync.
        const auto cookedPath = m_projectRoot / ".cache" / "scenes" / (m_scenePath.stem().string() + ".cooked");
        if (SceneSerializer::cookScene(m_scenePath, cookedPath, m_assetLib, m_projectRoot))
            LOG_INFO("Project", "Binary scene updated → %s", cookedPath.filename().string().c_str());
        std::string selName;
        if (m_editor.selected.is_alive())
            if (const Name* n = m_editor.selected.try_get<Name>()) selName = n->value;
        EditorPrefs::save(m_projectRoot, m_cam, selName);
        LOG_SUCCESS("Project", "Scene saved");
    }

    // ── Play ────────────────────────────────────────────────────────────────
    // The yaw, in degrees, that faces along (x, z) on the ground: 0 down -Z,
    // 90 down -X, as engGetPlayStart gives it.
    static float yawOf(float x, float z) { return std::atan2(-x, -z) * 57.2957795f; }
    void playWith(const EngineRuntime::PlayStart& start) {
        if (m_editor.simState != SimState::Editing) return;
        m_rt.setPlayStart(&start);
        play();
        m_rt.setPlayStart(nullptr);   // taken by that session, or by none
    }
    void play() {
        if (m_editor.simState == SimState::Paused) { m_editor.simState = SimState::Playing; return; }
        if (m_editor.simState != SimState::Editing) return;
        // Assets still streaming are snapshotted WITHOUT their meshes: the game
        // world is populated at once and gets no late async fixups.
        if (m_loader.pendingCount() > 0)
            LOG_WARN("Sim", "%d asset(s) still loading — they will be missing from this play session",
                     m_loader.pendingCount());
        // Snapshot mode: the runtime simulates a fresh copy of the edited
        // world, so Stop returns to the edit untouched.
        if (m_rt.startSimulation(EngineRuntime::SimMode::Snapshot)) {
            m_editor.simState = SimState::Playing;
            if (m_rt.kits().anyFailed()) m_kitLoadFailed = true;   // a kit failed to load: the UI says which
        }
    }
    void pause() {
        if (m_editor.simState == SimState::Playing) m_editor.simState = SimState::Paused;
        else if (m_editor.simState == SimState::Paused) m_editor.simState = SimState::Playing;
    }
    void stop() {
        if (m_editor.simState == SimState::Editing) return;
        m_rt.stopSimulation();
        m_cameraFinder.reset();   // the sim world died: drop its cached query
        m_editor.simState = SimState::Editing;
    }
    void togglePlay() { m_editor.simState == SimState::Editing ? play() : pause(); }
    // Play with the player starting at the editor camera's eye, facing where
    // it looks (WO-126). The game decides what to do with it (engGetPlayStart).
    void playFromHere() {
        EngineRuntime::PlayStart s;
        s.fromCamera = true;
        const bx::Vec3 f = m_cam.forward();
        s.position[0] = m_cam.position.x; s.position[1] = m_cam.position.y; s.position[2] = m_cam.position.z;
        s.yawDegrees = yawOf(f.x, f.z);
        playWith(s);
    }
    // ...or at the selected entity's place, facing its -Z: a spawn marker, say.
    // False with nothing selected.
    bool playFromSelection() {
        const flecs::entity e = m_editor.selected;
        if (!e || !e.is_alive() || !e.has<Transform>()) return false;
        float m[16];
        getWorldMatrix(e, m);
        EngineRuntime::PlayStart s;
        s.fromCamera = false;
        s.entity = e.id();
        s.position[0] = m[12]; s.position[1] = m[13]; s.position[2] = m[14];
        s.yawDegrees = yawOf(-m[8], -m[10]);   // its -Z, in the world
        playWith(s);
        return true;
    }
    bool playing() const { return m_editor.simState == SimState::Playing; }
    // Set when Play found a kit that would not load; the UI shows it once.
    bool takeKitLoadFailed() { return std::exchange(m_kitLoadFailed, false); }

    // An editor command (editor/core/editor_commands.h) the session carries
    // out. False: the front end's (Settings, which opens its window).
    bool runCommand(std::string_view id) {
        if (id == cmd::Save) saveScene();
        else if (id == cmd::Undo) m_editor.undoStack.undo(m_rt.ctx().ecs);
        else if (id == cmd::Redo) m_editor.undoStack.redo(m_rt.ctx().ecs);
        else if (id == cmd::PlayPause) togglePlay();
        else if (id == cmd::Stop) stop();
        else if (id == cmd::PlayFromHere) playFromHere();
        else if (id == cmd::PlayFromSelection) playFromSelection();
        // The selection and everything under it, beside itself; again after
        // moving the copy, the same step on (WO-126).
        else if (id == cmd::Duplicate) lay::duplicateSelected(m_rt.ctx().ecs, m_editor, m_duplicateRow);
        else if (id == cmd::Copy) copySelection();
        else if (id == cmd::Paste) paste();
        else if (id == cmd::StepFrame) stepFrame();
        else if (id == cmd::FrameSelected) frameSelected();
        else if (id == cmd::CreatePrefab || id == cmd::ApplyPrefab || id == cmd::RevertPrefab) {
            pfe::Env env = prefabEnv();
            std::string why;
            const bool ok = id == cmd::CreatePrefab ? !pfe::create(env, &why).empty()
                          : id == cmd::ApplyPrefab  ? pfe::apply(env, &why) >= 0
                                                    : pfe::revert(env, &why);
            if (!ok) LOG_WARN("Prefab", "%.*s: %s", (int)id.size(), id.data(), why.c_str());
        }
        // The scene's navigation mesh from its static bodies, kept in the
        // scene (WO-125). Not while playing: it is the edit's.
        else if (id == cmd::BakeNavigation) {
            if (playing()) return true;
            std::string why;
            if (!navt::bake(m_rt.ctx().ecs, m_editor, m_rt.meshBoundsFn(), &why))
                LOG_WARN("Nav", "Bake Navigation: %s", why.c_str());
        }
        else if (cmd::isGizmoCommand(id)) {
            if (playing()) return true;   // the play boundary: no authoring tool changes while playing
            if (id == cmd::GizmoTranslate) m_gizmo.operation = GizmoOp::Translate;
            else if (id == cmd::GizmoRotate) m_gizmo.operation = GizmoOp::Rotate;
            else if (id == cmd::GizmoScale) m_gizmo.operation = GizmoOp::Scale;
            else m_gizmo.mode = m_gizmo.mode == GizmoSpace::Local ? GizmoSpace::World : GizmoSpace::Local;
        }
        else return false;
        return true;
    }

    // ── The clipboard: Copy, Cut and Paste ───────────────────────────────────
    // The selection's tree as data (lay::copyTree), the editor's own: an
    // entity is not text another program could take. Cut is a Copy and the
    // front end's Delete, so it undoes as a Delete does.
    bool copySelection() {
        if (!m_editor.selected.is_alive()) return false;
        m_clipboard = lay::copyTree(m_rt.ctx().ecs, m_editor.selected);
        return !m_clipboard.empty();
    }
    bool canPaste() const { return !m_clipboard.empty() && m_editor.simState == SimState::Editing; }
    // A copy of what was copied, where it was, selected; one undo step.
    flecs::entity paste() {
        if (!canPaste()) return {};
        const flecs::entity e = lay::pasteTree(m_rt.ctx().ecs, m_clipboard);
        if (!e) return {};
        m_editor.undoStack.pushEntityAdd(e, "Paste");
        m_editor.selected = e;
        m_editor.sceneDirty = true;
        return e;
    }

    // Paused: one fixed step of the simulation, at the next frame.
    void stepFrame() { if (m_editor.simState == SimState::Paused) m_stepPending = true; }

    // The Scene View's camera moved back along its own view until the
    // selection fills about half of it: its mesh's bounds, scaled, or a
    // metre around it with none. The camera keeps its direction.
    bool frameSelected() {
        const flecs::entity e = m_editor.selected;
        if (!e.is_alive() || !e.has<Transform>()) return false;
        float m[16];
        getWorldMatrix(e, m);
        bx::Vec3 center{m[12], m[13], m[14]};
        float radius = 1.0f;
        const MeshRenderer* mr = e.try_get<MeshRenderer>();
        const Mesh* mesh = mr ? m_rt.ctx().assets.getMesh(mr->mesh) : nullptr;
        if (mesh && mesh->hasBounds()) {
            const bx::Vec3 c = mesh->boundsCenter(), size = mesh->boundsSize();
            center = {m[0] * c.x + m[4] * c.y + m[8] * c.z + m[12],
                      m[1] * c.x + m[5] * c.y + m[9] * c.z + m[13],
                      m[2] * c.x + m[6] * c.y + m[10] * c.z + m[14]};
            const float scale = std::max({bx::length({m[0], m[1], m[2]}), bx::length({m[4], m[5], m[6]}),
                                          bx::length({m[8], m[9], m[10]})});
            radius = std::max(0.05f, 0.5f * bx::length(size) * scale);
        }
        const float halfFov = 0.5f * m_rt.fov() * 0.017453292f;
        const float dist = radius / std::max(0.05f, std::sin(halfFov)) * 1.5f;
        m_cam.position = bx::sub(center, bx::mul(m_cam.forward(), dist));
        return true;
    }

    // What the prefab commands load and save entities with (WO-126).
    pfe::Env prefabEnv() {
        RuntimeContext& c = m_rt.ctx();
        return pfe::Env{c.ecs, m_editor, c.assets,
                        AssetStorage{c.assets, c.textures, c.materials, c.skeletons, c.clips},
                        sceneAssetsFor(c.assetService, &m_loader), c.primitives, m_projectRoot, m_assetLib,
                        &m_rt.clipLibrary()};
    }
    // An instance of a prefab file (project-relative) at `at`, selected.
    flecs::entity placePrefab(const std::string& path, const bx::Vec3* at) {
        pfe::Env env = prefabEnv();
        std::string why;
        const flecs::entity e = pfe::place(env, path, at, &why);
        if (!e) LOG_WARN("Prefab", "%s: %s", path.c_str(), why.c_str());
        return e;
    }

    // ── Drawing only for a reason (WO-061) ──────────────────────────────────
    // False: nothing to draw yet, and a wait has passed. With no reason this
    // waits for an event, waking ten times a second for other threads' work.
    template <class UiFn> bool waitForReason(UiFn&& ui) {
        findReasons(ui());
        if (playing() || m_redraw.active(seconds()) || m_rt.platform().shouldClose()) return true;
        if (m_rt.platform().waitEvents(0.1)) m_redraw.request(seconds(), "event");
        const UiActivity a = ui();
        findReasons(a);
        // A blinking text cursor needs a few frames a second.
        return m_rt.platform().shouldClose() ||
               m_redraw.due(seconds(), a.textInput ? 0.25 : edui::Redraw::kKeepAlive);
    }
    // Everything that changes the picture or that a frame must pick up. Asked
    // ten times a second while idle, so each question is cheap.
    void findReasons(const UiActivity& ui) {
        const double now = seconds();
        if (ui.input) m_redraw.request(now, "input");
        if (playing()) m_redraw.request(now, "playing");
        if (m_editor.simState != m_redrawnState) { m_redrawnState = m_editor.simState; m_redraw.request(now, "play state"); }
        if (ui.profilerOpen) m_redraw.request(now, "profiler");
        if (m_loader.pendingCount() > 0 || m_loader.parkedCount() > 0 || m_rt.assetService().pendingCount() > 0)
            m_redraw.request(now, "loading");
        if (m_cookService && m_cookService->isCooking()) m_redraw.request(now, "cooking");
        if (jobs::mainPending()) m_redraw.request(now, "job finished");
        if (const uint64_t n = elog::written(); n != m_logSeen) { m_logSeen = n; m_redraw.request(now, "log"); }
        // Spinners and animators play in the viewport while editing.
        if (m_editor.simState == SimState::Editing && !m_redraw.active(now) && animating())
            m_redraw.request(now, "animation");
    }
    edui::Redraw& redraw() { return m_redraw; }
    static double seconds() { return steadyNowNs() / 1e9; }

    // A turn of the loop in which nothing can be seen: no drawing, but loading
    // and a running simulation go on. After frameBegin.
    void tickHidden(float dt, bool anyFocused) {
        updateFrameCap(anyFocused);
        InputSystem::get().processEvents();
        drainLoader();
        if (playing()) m_rt.tickNoRender(dt);
        else jobs::pumpMain();
        m_rt.frameEnd(false);
    }

    // ── A drawn frame ───────────────────────────────────────────────────────
    // First in a drawn frame, after frameBegin: a kit's quit, the frame cap,
    // input, and one asset from the loader.
    void beginFrame(bool anyFocused) {
        if (std::exchange(m_kitQuit, false)) stop();
        updateFrameCap(anyFocused);
        InputSystem::get().processEvents();
        drainLoader();
    }

    // The Scene View's size in its own pixels, as laid out this frame. Its
    // render target follows once the size has held for a few frames.
    void setSceneViewSize(int w, int h) {
        m_desiredSceneW = std::max(w, 64);
        m_desiredSceneH = std::max(h, 64);
    }
    // The editor camera's view and projection for the scene target.
    void sceneCamera(float view[16], float proj[16]) const {
        m_cam.getViewMatrix(view);
        // sceneH() is 0 on a renderer without a framebuffer (render/renderer_null.h).
        const float aspect = m_rt.sceneH() > 0 ? float(m_rt.sceneW()) / float(m_rt.sceneH()) : 16.0f / 9.0f;
        viewmath::perspective(proj, m_rt.fov(), aspect, 0.1f, 1000.0f, m_rt.renderer().homogeneousDepth());
    }
    // The scene target to the view's size, the editor world drawn, and the
    // simulation stepped while playing. gizmoInUse: a drag in progress.
    void tickWorld(float dt, const float view[16], const float proj[16], bool gizmoInUse) {
        resizeSceneTarget();
        if (!playing()) drawNavigation();
        m_rt.tick(dt, view, proj, gizmoInUse);
        // Paused skips this: pause is "don't call tickSimulation", but for
        // Step Frame's one step.
        if (playing()) m_rt.tickSimulation(dt);
        else if (m_stepPending && m_editor.simState == SimState::Paused) m_rt.tickSimulation(EngineRuntime::kSimDt);
        m_stepPending = false;
    }
    // The navigation mesh, while its entity is selected: its polygons' edges
    // a little above the ground, blue, or orange when stale (navt::stale).
    // True if drawn.
    bool drawNavigation() {
        const flecs::entity e = m_editor.selected;
        const NavMesh* nm = e.is_alive() ? e.try_get<NavMesh>() : nullptr;
        if (!nm) return false;
        const std::vector<float>& lines = m_navOutline.of(*nm);
        if (lines.empty()) return false;
        m_navStale = navt::stale(m_rt.ctx().ecs, *nm);
        const dbg::Color c = m_navStale ? dbg::packRGBA(1.0f, 0.55f, 0.1f) : dbg::packRGBA(0.2f, 0.75f, 1.0f);
        dbg::DebugDraw& d = m_rt.debugDraw();
        constexpr float kLift = 0.05f;   // above the floor it lies on
        for (size_t i = 0; i + 5 < lines.size(); i += 6)
            d.line({lines[i], lines[i + 1] + kLift, lines[i + 2]}, {lines[i + 3], lines[i + 4] + kLift, lines[i + 5]}, c);
        return true;
    }
    bool navigationStale() const { return m_navStale; }

    // The Game View: the primary camera of the world being shown (the
    // simulation's while it runs), drawn into the game target with its grade.
    // False: no camera to draw from.
    bool renderGameView() {
        float view[16], proj[16], clear[4];
        // The game's screen's shape (the editor sets the target from it).
        const IRenderer& r = m_rt.renderer();
        const float aspect = r.gameViewW() > 0 && r.gameViewH() > 0 ? (float)r.gameViewW() / (float)r.gameViewH()
                                                                    : 16.0f / 9.0f;
        const bool inSim = m_editor.simState != SimState::Editing && m_rt.simulating();
        flecs::world& camWorld = inSim ? m_rt.simWorld() : m_rt.ctx().ecs;
        const ColourGrading* grading = nullptr;
        if (!m_cameraFinder.find(camWorld, view, proj, aspect, clear, m_rt.renderer().homogeneousDepth(), &grading))
            return false;
        // The game view shows the camera's grade, as the player will; the scene
        // view keeps the defaults.
        m_rt.renderer().setDisplayTransform(
            DisplayView::Game, resolveDisplayTransform(grading, m_rt.luts(), m_rt.project().projectRoot));
        m_rt.renderGameView(view, proj, clear, inSim ? &m_rt.simWorld() : nullptr);
        return true;
    }

    // This frame's panels' context. Valid only for the frame.
    EngineContext buildCtx() {
        auto& rc = m_rt.ctx();
        return EngineContext{rc.ecs, rc.assets, rc.textures, rc.materials, rc.project, m_editor, m_gizmo,
                             rc.assetLib, rc.primitives, rc.assetService, rc.sceneService, rc.skeletons,
                             rc.clips, rc.clipLibrary};
    }

    // Before the runtime shuts down: cached queries die before their worlds.
    void shutdown() { m_cameraFinder.reset(); }

    // ── What the front ends read and drive ──────────────────────────────────
    EngineRuntime& runtime() { return m_rt; }
    wsi::WindowHandle window() const { return m_window; }
    EditorState& editor() { return m_editor; }
    GizmoState& gizmo() { return m_gizmo; }
    EditorCamera& camera() { return m_cam; }
    AsyncLoader& loader() { return m_loader; }
    shortcuts::ShortcutMap& shortcuts() { return m_shortcuts; }
    const std::filesystem::path& projectRoot() const { return m_projectRoot; }

private:
    void initShortcuts() {
        // The platform says which convention it follows (Cmd vs Ctrl); the
        // user's rebindings live in ~/.engine/shortcuts.json. A bad file is
        // reported and ignored whole: the defaults still work.
        m_shortcuts.setConvention(m_rt.platform().keyboardConvention());
        shortcuts::defineEditorCommands(m_shortcuts);
        const auto path = ProjectContext::homeDir() / ".engine" / "shortcuts.json";
        if (std::ifstream in{path}) {
            std::stringstream ss;
            ss << in.rdbuf();
            std::string err;
            if (!m_shortcuts.overridesFromJson(ss.str(), err))
                LOG_WARN("Editor", "%s ignored: %s", path.string().c_str(), err.c_str());
        }
        for (const auto& c : m_shortcuts.conflicts())
            LOG_WARN("Editor", "shortcut %s is bound to both %s and %s", m_shortcuts.spell(c.chord).c_str(),
                     c.first.c_str(), c.second.c_str());
    }

    bool animating() {
        bool on = false;
        auto& ecs = m_rt.ctx().ecs;
        ecs.each([&](const Spinner& s) { on = on || s.speedYaw != 0.0f || s.speedPitch != 0.0f; });
        if (!on) ecs.each([&](const Animator& a) { on = on || a.playing; });
        return on;
    }

    void drainLoader() {
        AssetStorage storage{m_rt.ctx().assets, m_rt.ctx().textures, m_rt.ctx().materials, m_rt.ctx().skeletons,
                             m_rt.ctx().clips};
        m_loader.drainOne(storage);   // the legacy loader: one a frame
        retryMaterials();
    }

    // Material names the scene kept unresolved (UnresolvedMaterial, BUG-0267),
    // tried again once their cooks land: on a project's first open the scene
    // loads before its materials are cooked. Only while one is waiting, at
    // most twice a second, and the index is rescanned only if the cooked
    // materials changed: nothing at all for a scene whose names resolved.
    void retryMaterials() {
        flecs::world& w = m_rt.ctx().ecs;
        if (++m_materialRetryTick < 30) return;
        m_materialRetryTick = 0;
        AssetService* as = m_rt.ctx().assetService;
        if (!as || w.count<UnresolvedMaterial>() == 0 || !as->refreshMaterialIndex()) return;
        std::vector<std::pair<flecs::entity, MaterialHandle>> found;
        w.each([&](flecs::entity e, const UnresolvedMaterial& u, const MeshRenderer& mr) {
            if (mr.materialOverride.valid()) return;
            if (const MaterialHandle h = as->loadMaterialAsset(u.name.c_str()); h.valid()) found.emplace_back(e, h);
        });
        for (auto& [e, h] : found) {
            MeshRenderer mr = e.get<MeshRenderer>();
            mr.materialOverride = h;
            e.set<MeshRenderer>(mr);
            e.remove<UnresolvedMaterial>();
        }
        if (!found.empty()) LOG_INFO("Scene", "%zu material reference(s) resolved now that they are cooked", found.size());
    }

    // Editing in no focused window: ten frames a second (DR-0040). A detached
    // panel is a window too, so the front end says whether any has focus.
    // Playing, it is the game, under the game's caps.
    void updateFrameCap(bool anyFocused) {
        const auto& g = m_rt.project().graphics;
        const double cap = playing() ? g.maxFps : 0.0;
        const double away = playing() ? g.unfocusedMaxFps : anyFocused ? 0.0 : kUnfocusedEditorFps;
        // The game's vsync choice is for the game, not for editing it.
        if (const bool vs = !playing() || g.vsync; vs != m_vsync) { m_vsync = vs; m_rt.setVsync(vs); }
        if (cap == m_cap && away == m_unfocusedCap) return;
        m_cap = cap;
        m_unfocusedCap = away;
        m_rt.setFrameCap(cap, away);
    }

    // The scene target's aspect must equal the view's: the view stretches the
    // texture over itself. Supersampled by one factor (at most 2x); per-axis
    // factors would change the aspect. Recreated only once the size has held
    // for 5 frames (a live drag changes it every frame, and each recreation
    // churns 6 GPU resources) and differs by more than 8 px.
    void resizeSceneTarget() {
        const float ssaa = std::min(2.0f, std::max(1.0f, std::min((float)m_rt.width() / (float)m_desiredSceneW,
                                                                  (float)m_rt.height() / (float)m_desiredSceneH)));
        const int renderW = (int)(m_desiredSceneW * ssaa), renderH = (int)(m_desiredSceneH * ssaa);
        if (m_desiredSceneW == m_lastDesiredW && m_desiredSceneH == m_lastDesiredH) {
            if (m_desiredStableFrames < 1000) ++m_desiredStableFrames;
        } else {
            m_desiredStableFrames = 0;
            m_lastDesiredW = m_desiredSceneW;
            m_lastDesiredH = m_desiredSceneH;
        }
        if ((std::abs(renderW - m_rt.sceneW()) > 8 || std::abs(renderH - m_rt.sceneH()) > 8) &&
            m_desiredStableFrames >= 5)
            m_rt.createSceneFB(renderW, renderH);
    }

    static constexpr double kUnfocusedEditorFps = 10.0;

    EngineRuntime& m_rt;
    wsi::WindowHandle m_window = nullptr;   // owned by the runtime's platform
    // The scene's entities out of the world, then `rel` loaded in their place.
    // What leaves is what a save writes (a Name and a Transform), so a load
    // starts from nothing: it added to the world, and Reload Scene doubled the
    // scene (BUG-0274). The undo history and the selection were about the
    // entities that left, so they go too.
    void loadScene(const std::string& rel, const std::string& selName) {
        flecs::world& w = m_rt.ctx().ecs;
        std::vector<flecs::entity> leaving;
        w.query_builder<const Name, const Transform>().build()
            .each([&](flecs::entity e, const Name&, const Transform&) {
                if (!e.has<DemoGrid>()) leaving.push_back(e);
            });
        for (flecs::entity e : leaving)
            if (e.is_alive()) e.destruct();   // a parent takes its children with it
        m_editor.selected = flecs::entity{};
        m_editor.undoStack.clear();
        m_editor.sceneDirty = false;

        m_scenePath = m_projectRoot / rel;
        rememberScene(rel);
        AssetStorage storage{m_rt.ctx().assets, m_rt.ctx().textures, m_rt.ctx().materials, m_rt.ctx().skeletons,
                             m_rt.ctx().clips};
        SceneSerializer::loadAsync(m_scenePath, w, storage,
                                   sceneAssetsFor(m_rt.ctx().assetService, &m_loader), m_rt.ctx().primitives,
                                   m_projectRoot, m_rt.ctx().assetLib, &m_rt.clipLibrary());
        // Entities with a Name exist as soon as loadAsync returns. The
        // selection is saved by its Name component, so it is found by that:
        // a scene's entities have no flecs names (BUG-0258).
        if (!selName.empty())
            w.each([&](flecs::entity e, const Name& n) {
                if (!m_editor.selected && n.value == selName) m_editor.selected = e;
            });
    }
    // The open scene is the project's: project.json's lastScene (that key
    // only: ProjectContext::save would write every default into the file),
    // and first among the recent ones.
    void rememberScene(const std::string& rel) {
        ProjectContext& p = m_rt.project();
        if (p.lastScene != rel && !m_projectRoot.empty()) {
            p.lastScene = rel;
            const std::filesystem::path file = m_projectRoot / "project.json";
            nlohmann::json j;
            if (std::ifstream in(file); in) {
                try { j = jsonread::parseBounded(in); } catch (...) { j = nullptr; }
            }
            if (j.is_object()) {
                j["lastScene"] = rel;
                std::ofstream(file) << j.dump(2);
            }
        }
        if (!m_projectRoot.empty()) EditorPrefs::touchScene(m_projectRoot, rel);
    }
    // A scene's name to its path, or why not: a plain file name, new.
    bool sceneFor(const std::string& name, std::string& rel, std::string& error) const {
        if (name.empty() || name.front() == '.' || name.find_first_of("/\\:") != std::string::npos) {
            error = "a scene's name is a plain file name";
            return false;
        }
        rel = relative(m_rt.ctx().project.assetsRoot / "scenes" / (name + ".scene"));
        if (std::error_code ec; std::filesystem::exists(m_projectRoot / rel, ec)) {
            error = rel + " already exists";
            return false;
        }
        return true;
    }
    std::string relative(const std::filesystem::path& p) const {
        std::error_code ec;
        const std::filesystem::path r = std::filesystem::relative(p, m_projectRoot, ec);
        return (ec || r.empty() ? p : r).generic_string();
    }

    std::filesystem::path m_projectRoot, m_scenePath;
    AsyncLoader m_loader;
    assetlib::AssetRegistry* m_assetLib = nullptr;
    CookService* m_cookService = nullptr;
    int m_materialRetryTick = 0;
    EditorCamera m_cam;
    lay::TreeCopy m_clipboard;       // Copy's tree, for Paste
    bool m_stepPending = false;      // Step Frame, at the next tick
    PrimaryCameraFinder m_cameraFinder;   // the game view's camera (a cached query)
    EditorState m_editor;
    GizmoState m_gizmo;
    shortcuts::ShortcutMap m_shortcuts;
    edui::Redraw m_redraw;
    uint64_t m_logSeen = 0;
    SimState m_redrawnState = SimState::Editing;
    bool m_vsync = false;                     // as last set; the first frame sets it
    double m_cap = -1.0, m_unfocusedCap = -1.0;
    bool m_kitQuit = false;                   // a kit asked to quit: its Play stops between frames
    bool m_kitLoadFailed = false;
    int m_desiredSceneW = 1280, m_desiredSceneH = 720;
    int m_lastDesiredW = 0, m_lastDesiredH = 0, m_desiredStableFrames = 0;
    lay::DuplicateRow m_duplicateRow;   // Duplicate's "in a row" (WO-126)
    navt::Outline m_navOutline;     // the selected navigation mesh, decoded once per bake
    bool m_navStale = false;
};
