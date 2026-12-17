/* c_module_declares: a C module that declares its component as data
 * (EngModuleDesc.components) and does nothing else. c_kit_host_test loads it
 * as a project kit and finds declares.Marker in the edited world, addable,
 * before any Play: the editor registers a kit's declared components when the
 * kit loads, so a designer can add them without pressing Play first. */
#define ENG_CLIENT_IMPLEMENTATION
#include <eng/eng_client.h>

typedef struct { float weight; uint32_t kind; } Marker;

static const EngFieldDesc g_fields[] = {
    { "weight", ENG_FIELD_F32, 0, 0, 0 }, { "kind", ENG_FIELD_U32, 4, 0, 0 },
};
static const Marker g_defaults = { 2.5f, 7 };
static const EngComponentDesc g_marker = {
    sizeof(EngComponentDesc), 0, "declares.Marker", sizeof(Marker), 4, g_fields, 2,
    ENG_COMPONENT_EDITOR_ADDABLE, &g_defaults, NULL,
};
static const EngComponentDesc* const g_declared[] = { &g_marker };

static EngComponent g_foundAtStart = 0;
static EngResult onWorldStart(EngWorld* w, void* state, void** world_state) {
    (void)state; (void)world_state;
    g_foundAtStart = engFindComponent(w, "declares.Marker");
    return g_foundAtStart ? ENG_OK : ENG_ERROR_NOT_FOUND;   /* declared: in the world before this */
}

ENG_MODULE_EXPORT const EngModuleDesc* engModuleEntry(EngGetProcFn get_proc);
ENG_MODULE_EXPORT const EngModuleDesc* engModuleEntry(EngGetProcFn get_proc) {
    static const EngModuleDesc module = {
        sizeof(EngModuleDesc), ENG_API_VERSION, "declares", "0.1", NULL, 0, 0,
        NULL, NULL, onWorldStart, NULL, g_declared, 1, 0,
    };
    if (engClientLoad(get_proc, NULL) != ENG_OK) return NULL;
    return &module;
}
