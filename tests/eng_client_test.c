/* eng_client_test — a kit's loader against an engine that lacks functions the
 * kit's headers name (BUG-0145). One missing function used to fail the whole
 * load, so adding any function to the API stopped a newer kit from loading into
 * an older engine, whether it called that function or not.
 *
 * Also ENG_INIT as a C expression: passed, assigned and returned (BUG-0146).
 * No engine here: get_proc gives stand-ins. */
#define ENG_CLIENT_IMPLEMENTATION
#include <eng/eng_client.h>
#include <stdio.h>
#include <string.h>

static int g_failures = 0;
static void check(int ok, const char* what) {
    printf("  %s  %s\n", ok ? "ok  " : "FAIL", what);
    if (!ok) ++g_failures;
}

static uint32_t fakeVersion(void) { return ENG_API_VERSION; }
static int g_calls = 0, g_logs = 0;
static char g_log[256];
/* The engine's last error: kept until a later call fails, as the engine's is. */
static const char* g_engineError = "no error";
static int g_fail = 0;
static const char* fakeLastError(void) { return g_engineError; }
static EngResult fakeSetName(EngWorld* w, EngEntity e, const char* n) {
    (void)w; (void)e; (void)n; ++g_calls;
    if (g_fail) { g_engineError = "the engine refused the name"; return ENG_ERROR_REFUSED; }
    return ENG_OK;
}
static void fakeLog(EngLogLevel l, const char* c, const char* m) {
    (void)l; (void)c; ++g_logs;
    strncpy(g_log, m, sizeof g_log - 1);
}

static int g_mode = 0;   /* 0: some functions; 1: no version; 2: none */
static EngProc getProc(const char* name) {
    if (g_mode == 2) return NULL;
    if (!strcmp(name, "engGetApiVersion")) return g_mode == 1 ? NULL : (EngProc)fakeVersion;
    if (!strcmp(name, "engSetEntityName")) return (EngProc)fakeSetName;
    if (!strcmp(name, "engLog")) return (EngProc)fakeLog;
    if (!strcmp(name, "engGetLastErrorMessage")) return (EngProc)fakeLastError;
    return NULL;
}

static EngWindowDesc made(void) { return ENG_INIT(EngWindowDesc); }
static uint32_t sizeOf(EngWindowDesc d) { return d.struct_size + d.width; }
static EngQueryBatch g_static = ENG_INIT_STATIC(EngQueryBatch);

int main(void) {
    const char* missing = "unset";
    int calls = 0;
    EngWindowDesc d = ENG_INIT(EngWindowDesc);

    printf("-- before a load\n");
    check(engSetEntityName(NULL, 1, "x") == ENG_ERROR_UNSUPPORTED, "a call is refused, not a crash");
    check(engClientHas("engSetEntityName") == ENG_FALSE, "nothing is there");
    check(strstr(engGetLastErrorMessage(), "engSetEntityName") != NULL, "and the last error says which call");

    printf("-- an engine with some of the functions\n");
    check(engClientLoad(getProc, &missing) == ENG_OK, "the kit loads");
    check(missing && strcmp(missing, "unset"), "and is told one it lacks");
    check(engSetEntityName(NULL, 1, "x") == ENG_OK && g_calls == 1, "what is there is called");
    check(engClientHas("engSetEntityName") == ENG_TRUE, "and said to be there");
    check(engClientHas("engPlaySound") == ENG_FALSE && engClientHas("engNoSuch") == ENG_FALSE && engClientHas(NULL) == ENG_FALSE, "what is not is not");
    check(engPlaySound(NULL, "x", NULL) == ENG_ERROR_UNSUPPORTED, "calling what is missing is refused");
    check(g_logs == 1 && strstr(g_log, "engPlaySound") != NULL, "with its name in the log");
    engPlaySound(NULL, "x", NULL);
    check(g_logs == 1, "once, not at every call");
    check(engPlaySoundAt(NULL, "x", (EngVec3){0, 0, 0}, NULL) == ENG_ERROR_UNSUPPORTED && g_logs == 2, "once for each function");
    check(engGetAnimationDuration(NULL, 0, NULL) == ENG_ERROR_UNSUPPORTED && engFindEntity(NULL, "x") == 0 && engGetProc("x") == NULL, "one that gives a value gives zero");
    check(engGetLastErrorMessage() != NULL, "the error message is never NULL");
    check(engQueryEnd(NULL) == ENG_ERROR_UNSUPPORTED, "so is ending an iteration");

    /* The engine cannot know of a call it lacks, so its last error was an
     * earlier call's, unrelated (BUG-0163). */
    printf("-- the last error after a call the engine lacks\n");
    g_engineError = "entity 12345678 has been destroyed";
    check(engPlaySound(NULL, "x", NULL) == ENG_ERROR_UNSUPPORTED, "a missing call fails");
    check(strstr(engGetLastErrorMessage(), "engPlaySound") != NULL, "and the last error names it, not an earlier failure");
    check(strstr(engGetLastErrorMessage(), "engPlaySound") != NULL, "asked again, the same");
    check(engSetEntityName(NULL, 1, "x") == ENG_OK && strstr(engGetLastErrorMessage(), "engPlaySound") != NULL,
          "a call that works leaves it, as the engine leaves its own");
    g_fail = 1;
    check(engSetEntityName(NULL, 1, "x") == ENG_ERROR_REFUSED, "a later call the engine refuses");
    check(!strcmp(engGetLastErrorMessage(), "the engine refused the name"), "is the last error then");
    g_fail = 0;

    printf("-- not an engine\n");
    missing = NULL;
    g_mode = 1;
    calls = g_calls;
    check(engClientLoad(getProc, &missing) == ENG_ERROR_ABI_MISMATCH, "no version: the load fails");
    check(engSetEntityName(NULL, 1, "x") == ENG_ERROR_UNSUPPORTED && g_calls == calls, "and nothing from before is called");
    g_mode = 2;
    check(engClientLoad(getProc, NULL) == ENG_ERROR_ABI_MISMATCH, "no functions at all: the load fails");
    check(engClientLoad(NULL, &missing) == ENG_ERROR_INVALID_ARGUMENT, "no get_proc: the load fails");
    g_mode = 0;
    check(engClientLoad(getProc, NULL) == ENG_OK && engSetEntityName(NULL, 1, "x") == ENG_OK, "a later load works");

    printf("-- ENG_INIT\n");
    check(d.struct_size == sizeof d && d.width == 0, "starts a struct");
    d.width = 7;
    d = ENG_INIT(EngWindowDesc);
    check(d.struct_size == sizeof d && d.width == 0, "is assigned");
    check(sizeOf(ENG_INIT(EngWindowDesc)) == sizeof d, "is passed");
    check(made().struct_size == sizeof d, "is returned");
    check(g_static.struct_size == sizeof g_static, "ENG_INIT_STATIC starts one at file scope");

    printf(g_failures ? "FAILED: %d\n" : "all passed\n", g_failures);
    return g_failures ? 1 : 0;
}
