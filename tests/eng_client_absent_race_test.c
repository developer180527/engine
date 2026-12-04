/* eng_client_absent_race_test — a function the engine lacks, called from two
 * threads at once: it is logged once, and its "said once" flag is not a data
 * race (WO-112: a plain static int was, seen by TSan). The TSan lane runs this
 * too, which is where a race shows. */
#define ENG_CLIENT
#define ENG_CLIENT_IMPLEMENTATION
#include <eng/eng_client.h>

#include <pthread.h>
#include <stdio.h>
#include <string.h>

static volatile long g_logged = 0;
static uint32_t ver(void) { return ENG_API_VERSION; }
static void logged(EngLogLevel level, const char* category, const char* message) {
    (void)level; (void)category; (void)message;
    __atomic_fetch_add(&g_logged, 1L, __ATOMIC_RELAXED);
}
static const char* lastError(void) { return ""; }
/* An engine with three functions: everything else is absent. */
static void* proc(const char* name) {
    if (!strcmp(name, "engGetApiVersion")) return (void*)ver;
    if (!strcmp(name, "engLog")) return (void*)logged;
    if (!strcmp(name, "engGetLastErrorMessage")) return (void*)lastError;
    return NULL;
}
static void* caller(void* unused) {
    const EngVec3 z = {0, 0, 0};
    int i;
    (void)unused;
    for (i = 0; i < 2000; ++i) (void)engDrawLine(NULL, z, z, z);
    return NULL;
}
int main(void) {
    pthread_t a, b;
    int bad = 0;
    if (engClientLoad((EngGetProcFn)proc, NULL) != ENG_OK) { printf("FAIL  the client did not load\n"); return 1; }
    pthread_create(&a, NULL, caller, NULL);
    pthread_create(&b, NULL, caller, NULL);
    pthread_join(a, NULL);
    pthread_join(b, NULL);
    if (g_logged != 1) { printf("FAIL  logged %ld times, not once\n", (long)g_logged); bad = 1; }
    else printf("ok    4000 calls from two threads, logged once\n");
    if (engDrawLine(NULL, (EngVec3){0, 0, 0}, (EngVec3){0, 0, 0}, (EngVec3){0, 0, 0}) != ENG_ERROR_UNSUPPORTED) {
        printf("FAIL  an absent function did not say UNSUPPORTED\n"); bad = 1;
    } else printf("ok    and each call says UNSUPPORTED\n");
    printf(bad ? "FAILED\n" : "PASSED\n");
    return bad;
}
