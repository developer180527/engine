/* editor_part_fixture: a kit's editor part (eng_editor.h, WO-137) for
 * editor_modules_test. One window, "panel", with a label and a button built
 * through libgui's C API as a kit builds it (eng_libgui_client.h), and a
 * Tools item that opens it. Counts what the editor does with it in a struct
 * the test reads through fixtureCounts. */
#define ENG_CLIENT_IMPLEMENTATION
#include <eng/eng_client.h>
#define ENG_LIBGUI_CLIENT_IMPLEMENTATION
#include <eng_libgui/eng_libgui_client.h>
#define ENG_EDITOR_CLIENT_IMPLEMENTATION
#include <eng_editor/eng_editor.h>

typedef struct FixtureCounts { int loads, unloads, draws, runs, clicks; EngResult twice, late, open, openMissing; } FixtureCounts;
static FixtureCounts g_counts;
static EngEditor* g_editor;

ENG_MODULE_EXPORT FixtureCounts* fixtureCounts(void);
ENG_MODULE_EXPORT FixtureCounts* fixtureCounts(void) { return &g_counts; }
/* The test asks for an add after on_load, which must be refused. */
ENG_MODULE_EXPORT EngResult fixtureAddLate(void);

static void drawPanel(EngEditor* e, struct LibguiUi* ui, void* user) {
    (void)e;
    ++g_counts.draws;
    ++*(int*)user;
    libgui_label(ui, "Hello from a kit's editor part");
    if (libgui_button(ui, "Generate").clicked) ++g_counts.clicks;
}
static int g_drawUser;

static void openPanel(EngEditor* e, void* user) {
    (void)user;
    ++g_counts.runs;
    g_counts.open = engEditorOpenWindow(e, "panel");
    g_counts.openMissing = engEditorOpenWindow(e, "nope");
}

EngResult fixtureAddLate(void) {
    EngEditorWindowDesc w = ENG_INIT(EngEditorWindowDesc);
    w.id = "late";
    w.title = "Late";
    w.draw = drawPanel;
    return engEditorAddWindow(g_editor, &w);
}

static EngResult onLoad(EngEditor* e, void** state) {
    EngEditorWindowDesc w = ENG_INIT(EngEditorWindowDesc);
    EngEditorMenuItemDesc m = ENG_INIT(EngEditorMenuItemDesc);
    EngResult r;
    (void)state;
    ++g_counts.loads;
    g_editor = e;
    w.id = "panel";
    w.title = "Fixture Panel";
    w.draw = drawPanel;
    w.user = &g_drawUser;
    if ((r = engEditorAddWindow(e, &w)) != ENG_OK) return r;
    g_counts.twice = engEditorAddWindow(e, &w);
    m.label = "Fixture Panel";
    m.run = openPanel;
    return engEditorAddMenuItem(e, &m);
}
static void onUnload(EngEditor* e, void* state) { (void)e; (void)state; ++g_counts.unloads; }

ENG_MODULE_EXPORT const EngEditorModuleDesc* engEditorModuleEntry(EngGetProcFn get_proc);
ENG_MODULE_EXPORT const EngEditorModuleDesc* engEditorModuleEntry(EngGetProcFn get_proc) {
    static const EngEditorModuleDesc d = { sizeof(EngEditorModuleDesc), ENG_API_VERSION, "fixture", "0.1", onLoad, onUnload };
    if (engClientLoad(get_proc, NULL) != ENG_OK || engEditorClientLoad(get_proc) != ENG_OK) return NULL;
    (void)engLibguiClientLoad(get_proc);   /* no game UI in this build: the window draws nothing */
    return &d;
}
