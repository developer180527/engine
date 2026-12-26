/* eng_client_absent_race_test — a function the engine lacks, called from two
 * threads at once: it is logged once, and its "said once" flag is not a data
 * race (WO-112: a plain static int was, seen by TSan). The TSan lane runs this
 * too, which is where a race shows. */
#define ENG_CLIENT
#define ENG_CLIENT_IMPLEMENTATION
#include <eng/eng_client.h>

#include <stdio.h>
#include <string.h>

/* Two threads and a counter, on each OS's own: pthreads, or Win32 (WO-157). */
#if defined(_WIN32)
#  define WIN32_LEAN_AND_MEAN
#  include <windows.h>
#  define COUNT_ONE(p) InterlockedIncrement(p)
typedef HANDLE Thread;
#  define THREAD_FN DWORD WINAPI
#  define THREAD_RETURN 0
#  define START(t, fn) ((t) = CreateThread(NULL, 0, (fn), NULL, 0, NULL))
#  define JOIN(t) (WaitForSingleObject((t), INFINITE), CloseHandle(t))
#else
#  include <pthread.h>
#  define COUNT_ONE(p) __atomic_fetch_add((p), 1L, __ATOMIC_RELAXED)
typedef pthread_t Thread;
#  define THREAD_FN void*
#  define THREAD_RETURN NULL
#  define START(t, fn) pthread_create(&(t), NULL, (fn), NULL)
#  define JOIN(t) pthread_join((t), NULL)
#endif

static volatile long g_logged = 0;
static uint32_t ver(void) { return ENG_API_VERSION; }
static void logged(EngLogLevel level, const char* category, const char* message) {
    (void)level; (void)category; (void)message;
    COUNT_ONE(&g_logged);
}
static const char* lastError(void) { return ""; }
/* An engine with three functions: everything else is absent. */
/* An EngGetProcFn in its own type: called through a pointer of another type
 * (it returned void*, cast at the call) is undefined, and Linux's UBSan stops
 * there (-fsanitize=function). */
static EngProc proc(const char* name) {
    if (!strcmp(name, "engGetApiVersion")) return (EngProc)ver;
    if (!strcmp(name, "engLog")) return (EngProc)logged;
    if (!strcmp(name, "engGetLastErrorMessage")) return (EngProc)lastError;
    return NULL;
}
static THREAD_FN caller(void* unused) {
    const EngVec3 z = {0, 0, 0};
    int i;
    (void)unused;
    for (i = 0; i < 2000; ++i) (void)engDrawLine(NULL, z, z, z);
    return THREAD_RETURN;
}
int main(void) {
    Thread a, b;
    int bad = 0;
    if (engClientLoad(proc, NULL) != ENG_OK) { printf("FAIL  the client did not load\n"); return 1; }
    START(a, caller);
    START(b, caller);
    JOIN(a);
    JOIN(b);
    if (g_logged != 1) { printf("FAIL  logged %ld times, not once\n", (long)g_logged); bad = 1; }
    else printf("ok    4000 calls from two threads, logged once\n");
    if (engDrawLine(NULL, (EngVec3){0, 0, 0}, (EngVec3){0, 0, 0}, (EngVec3){0, 0, 0}) != ENG_ERROR_UNSUPPORTED) {
        printf("FAIL  an absent function did not say UNSUPPORTED\n"); bad = 1;
    } else printf("ok    and each call says UNSUPPORTED\n");
    printf(bad ? "FAILED\n" : "PASSED\n");
    return bad;
}
