/* eng_exit_without_destroy_test: a program may exit() with the engine still
 * alive (BUG-0117). It used to abort: the job pool's worker threads live in a
 * static std::vector<std::thread>, joined only by EngineRuntime::shutdown, so
 * exit() destroyed joinable threads and std::terminate ran (SIGABRT, and the
 * exit code the program asked for was lost). Passes when it exits 0, the code
 * it asks exit() for. */
#include <eng/engine.h>
#include <eng/eng_world.h>

#include <stdio.h>
#include <stdlib.h>

int main(void) {
    setvbuf(stdout, NULL, _IONBF, 0);
    EngEngineDesc d = ENG_INIT(EngEngineDesc);
    d.api_version = ENG_API_VERSION;
    d.pacing = ENG_PACING_HOST;
    EngEngine* e = NULL;
    if (engCreateEngine(&d, &e) != ENG_OK) { printf("FAIL engCreateEngine: %s\n", engGetLastErrorMessage()); return 1; }
    EngWorldDesc wd = ENG_INIT(EngWorldDesc);
    EngWorld* w = NULL;
    if (engCreateWorld(e, &wd, &w) != ENG_OK) { printf("FAIL engCreateWorld: %s\n", engGetLastErrorMessage()); return 1; }
    for (int i = 0; i < 3; ++i) engStepWithDelta(e, 1.0 / 60, NULL);   /* the job pool is up */
    printf("exit(0) with the engine alive\n");
    exit(0);
}
