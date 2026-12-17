/* UNSTABLE (0.x): see eng_base.h. Internal tooling for the owner's own kits
 * (DR-0048): no promise to code outside this repository.
 *
 * eng_editor.h: a kit's editor part (WO-137). Its own windows, docked and
 * saved in the layout like the editor's, built with libgui's C API; and items
 * in the editor's Tools menu.
 *
 * An editor part is a shared library of its own, named beside the kit's
 * runtime library in project.json:
 *
 *   "kits": [{"name": "houses", "module": "...houses_kit.so",
 *             "editor": "...houses_editor.so"}]
 *
 * The editor loads it when the project opens and keeps it while the project
 * is open, Play or not. A game never loads it: a player's engGetProc returns
 * NULL for every engEditor* function, and engine_build leaves "editor" out of
 * the shipped project.json, so nothing of it ships (DR-0032).
 *
 * It exports one function, engEditorModuleEntry, and reaches the editor only
 * through the get_proc it is given. Build it with ENG_CLIENT (eng_client.h)
 * and, in one source file:
 *
 *   #define ENG_CLIENT_IMPLEMENTATION
 *   #include <eng/eng_client.h>
 *   #define ENG_LIBGUI_CLIENT_IMPLEMENTATION
 *   #include <eng_libgui/eng_libgui_client.h>
 *   #define ENG_EDITOR_CLIENT_IMPLEMENTATION
 *   #include <eng_editor/eng_editor.h>
 *
 *   ENG_MODULE_EXPORT const EngEditorModuleDesc* engEditorModuleEntry(EngGetProcFn get_proc) {
 *       if (engClientLoad(get_proc, NULL) != ENG_OK || engLibguiClientLoad(get_proc) != ENG_OK ||
 *           engEditorClientLoad(get_proc) != ENG_OK) return NULL;
 *       static const EngEditorModuleDesc d = { sizeof d, ENG_API_VERSION, "houses", "0.1", onLoad, NULL };
 *       return &d;
 *   }
 *
 * In on_load it adds its windows and menu items. Everything here is on the
 * editor's main thread: a draw or run callback never comes from a job. */
#ifndef ENG_EDITOR_H
#define ENG_EDITOR_H
#include <eng/eng_module.h> /* EngGetProcFn, ENG_MODULE_EXPORT */

ENG_EXTERN_C_BEGIN

struct LibguiUi;              /* libgui.h's handle */
typedef struct EngEditor EngEditor;

/* What engEditorModuleEntry returns. The description and its strings must
 * live until on_unload has run: a static const is the usual shape. */
typedef struct EngEditorModuleDesc {
    uint32_t struct_size;     /* sizeof(EngEditorModuleDesc) */
    uint32_t api_version;     /* ENG_API_VERSION this was built against */
    const char* name;         /* unique among the project's editor parts */
    const char* version;      /* shown in errors; may be NULL */
    /* At the project's open. Add windows and menu items here. Failing: the
     * part is not loaded, its windows and items are removed, and the editor
     * says why, naming it. */
    EngResult (*on_load)(EngEditor* editor, void** state);
    /* At the project's close, last. Its windows are already gone. */
    void (*on_unload)(EngEditor* editor, void* state);
} EngEditorModuleDesc;
typedef const EngEditorModuleDesc* (*EngEditorModuleEntryFn)(EngGetProcFn get_proc);

/* ── Windows ──
 * A dock tab, closed until opened (engEditorOpenWindow, the Window menu or
 * a saved layout). While shown, draw builds its contents each time the editor
 * draws, on `ui`, inside a scrolling area the editor made: libgui's C API as
 * eng_libgui_client.h gives it. Nothing else of libgui's (a frame, docking)
 * is the window's to call. */
typedef struct EngEditorWindowDesc {
    uint32_t struct_size;     /* ENG_INIT(EngEditorWindowDesc) */
    uint32_t reserved;        /* must be zero */
    const char* id;           /* unique within the part: "generator". Saved in the layout. */
    const char* title;        /* the tab's text */
    void (*draw)(EngEditor* editor, struct LibguiUi* ui, void* user);
    void* user;               /* given back to draw */
} EngEditorWindowDesc;
/* From on_load only (ENG_ERROR_REFUSED after it). The id twice in one part
 * is ENG_ERROR_REFUSED; no id, title or draw is ENG_ERROR_INVALID_ARGUMENT. */
ENG_API EngResult engEditorAddWindow(EngEditor* editor, const EngEditorWindowDesc* desc);
/* Shows the part's window and brings it forward. ENG_ERROR_NOT_FOUND for an
 * id it never added. */
ENG_API EngResult engEditorOpenWindow(EngEditor* editor, const char* id);

/* ── Menu items ──
 * In the Tools menu, below the editor's own, in the order added. */
typedef struct EngEditorMenuItemDesc {
    uint32_t struct_size;     /* ENG_INIT(EngEditorMenuItemDesc) */
    uint32_t reserved;        /* must be zero */
    const char* label;        /* "Building Generator" */
    void (*run)(EngEditor* editor, void* user);
    void* user;               /* given back to run */
} EngEditorMenuItemDesc;
/* From on_load only. No label or run is ENG_ERROR_INVALID_ARGUMENT. */
ENG_API EngResult engEditorAddMenuItem(EngEditor* editor, const EngEditorMenuItemDesc* desc);

/* ── For the part's library (ENG_CLIENT) ──
 * Fills the engEditor* stubs from get_proc. ENG_ERROR_UNSUPPORTED, no stub
 * filled, when get_proc is not an editor's (a player's, a headless host's). */
EngResult engEditorClientLoad(EngGetProcFn get_proc);

#if defined(ENG_CLIENT) && defined(ENG_EDITOR_CLIENT_IMPLEMENTATION)
static struct {
    EngResult (*addWindow)(EngEditor*, const EngEditorWindowDesc*);
    EngResult (*openWindow)(EngEditor*, const char*);
    EngResult (*addMenuItem)(EngEditor*, const EngEditorMenuItemDesc*);
} eng_editor_procs;
EngResult engEditorClientLoad(EngGetProcFn get_proc) {
    if (!get_proc) return ENG_ERROR_INVALID_ARGUMENT;
    eng_editor_procs.addWindow = (EngResult (*)(EngEditor*, const EngEditorWindowDesc*))get_proc("engEditorAddWindow");
    eng_editor_procs.openWindow = (EngResult (*)(EngEditor*, const char*))get_proc("engEditorOpenWindow");
    eng_editor_procs.addMenuItem = (EngResult (*)(EngEditor*, const EngEditorMenuItemDesc*))get_proc("engEditorAddMenuItem");
    if (eng_editor_procs.addWindow && eng_editor_procs.openWindow && eng_editor_procs.addMenuItem) return ENG_OK;
    eng_editor_procs.addWindow = NULL;
    eng_editor_procs.openWindow = NULL;
    eng_editor_procs.addMenuItem = NULL;
    return ENG_ERROR_UNSUPPORTED;
}
ENG_API EngResult engEditorAddWindow(EngEditor* e, const EngEditorWindowDesc* d) {
    return eng_editor_procs.addWindow ? eng_editor_procs.addWindow(e, d) : ENG_ERROR_UNSUPPORTED;
}
ENG_API EngResult engEditorOpenWindow(EngEditor* e, const char* id) {
    return eng_editor_procs.openWindow ? eng_editor_procs.openWindow(e, id) : ENG_ERROR_UNSUPPORTED;
}
ENG_API EngResult engEditorAddMenuItem(EngEditor* e, const EngEditorMenuItemDesc* d) {
    return eng_editor_procs.addMenuItem ? eng_editor_procs.addMenuItem(e, d) : ENG_ERROR_UNSUPPORTED;
}
#endif

ENG_EXTERN_C_END
#endif /* ENG_EDITOR_H */
