// runtime_raii_exit_test — an EngineRuntime that goes out of scope without
// shutdown() still exits cleanly.
//
// ~EngineRuntime() was `= default`, so a host that returned before calling
// shutdown() (any early error path: kit_lifecycle_test's "combat kit did not
// load" was one) left the engine's worker threads running into static
// destruction, and the process ended in std::terminate ("libc++abi:
// terminating", SIGABRT) instead of its own exit code. RAII is the C++ rule a
// host will assume; the destructor now shuts the engine down. ctest checks the
// exit code: 0 here, never an abort.
#include "runtime/platform/headless_platform.h"
#include "runtime/runtime.h"

#include <cstdio>
#include <memory>

int main() {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    {
        EngineRuntime rt;
        EngineConfig cfg;
        cfg.defaultScene = false;
        cfg.openAssetDatabase = false;
        if (!rt.init(cfg, std::make_unique<HeadlessPlatform>())) {
            std::printf("FAIL: init\n");
            return 1;
        }
        rt.attachPlugins();
        rt.startSimulation();
        rt.tickNoRender(1.0f / 60.0f);
        // No stopSimulation, no shutdown: the destructor has to do both.
    }
    std::printf("runtime_raii_exit_test: the engine went out of scope running, and the process exits normally\n");
    return 0;
}
