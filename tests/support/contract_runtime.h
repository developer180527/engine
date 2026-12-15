#pragma once
// ── contract_runtime — a test's EngineRuntime drawing behind the contract ────
// Since WO-099 slice 13 a drawing renderer is made only behind
// EngRendererProvider, over a C world the host makes; an EngineRuntime booted
// on its own is refused it. A test that measures the engine with a window
// does what engine_host does: it hands over forward-bgfx's table, makes a C
// world over the engine's world and attaches the renderer to it. Release
// after rt.shutdown(): the renderer that read the world is gone by then.
#include "capi/eng_internal.h"
#include "runtime/runtime.h"

#include <cstdio>
#include <memory>
#include <string>

struct ContractRuntime {
    EngWorld* world = nullptr;

    // init() with forward-bgfx behind the contract. False, with why printed:
    // the engine did not start, or the renderer could not.
    bool init(EngineRuntime& rt, EngineConfig cfg, std::unique_ptr<IPlatform> platform) {
        cfg.rendererContract = true;
        cfg.contractRenderer = engInternalGameRenderer();
        if (!rt.init(cfg, std::move(platform))) {
            std::printf("  the engine did not start: %s\n", rt.bootError().c_str());
            return false;
        }
        if (!rt.contractRendererPending()) return true;   // `none`: nothing to attach
        world = engInternalAcquireKitWorld(&rt, rt.ctx().ecs);
        std::string why;
        if (!rt.attachContractRenderer(world, why)) {
            std::printf("  the renderer could not start: %s\n", why.c_str());
            return false;
        }
        return true;
    }
    void release() {
        if (world) engInternalReleaseKitWorld(world);
        world = nullptr;
    }
};
