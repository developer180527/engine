#pragma once
// ── gpu_backend — which renderer's device the upload seam reaches ───────────
//
// RENDERER-INTERNAL: included by render/gpu.cpp (the dispatcher) and by each
// renderer that implements the seam. Nothing in src/assets or src/runtime
// includes it; they call gpu.h and never know which backend answered.
//
// The engine has more than one renderer, chosen per project at run time
// (forward-bgfx, forward-wgpu: WO-146; forward-librhi: WO-090), all linked into one
// client. The asset path uploads through gpu.h without knowing which is in
// use, so gpu.h dispatches through the table the running renderer installed
// at init and removed at shutdown. With none installed (a dedicated server, a
// cook worker, most tests, a renderer that is down) there is no device: every
// create returns an invalid handle and staging returns null, as before.
//
// A table of plain functions rather than an interface with virtuals: the seam
// is free functions over handles (docs/contracts/gpu-seam.md), and one
// backend is installed at a time, so it needs no object of its own.
//
// HANDLES belong to the backend that made them. A renderer uninstalls before
// its device goes, and every handle it gave out is dead from then on: the
// dispatcher's destroys become no-ops, as they were when the bgfx device went
// down before the registries.
#include "render/gpu.h"

namespace gpu {

struct Backend {
    const char* name;   // "bgfx", "wgpu", "librhi": for logs

    // Staging. Thread-safe: loader workers call these.
    Blob* (*copy)(const void* data, uint32_t bytes);
    Blob* (*alloc)(uint32_t bytes);
    // The caller's bytes, released through `release` when consumed (gpu.h).
    Blob* (*adopt)(void* data, uint32_t bytes, ReleaseFn release, void* user);
    void* (*blobData)(Blob* b);
    uint32_t (*blobSize)(const Blob* b);

    // Creation, main thread. Each consumes its blob (gpu.h, Blob).
    VertexBufferHandle (*createVertexBuffer)(Blob* data, VertexFlags flags);
    IndexBufferHandle (*createIndexBuffer)(Blob* data, IndexFormat fmt);
    // Thread-safe: a capability query against a device's fixed caps.
    bool (*textureFormatSupported)(uint32_t format, ColourSpace cs);
    TextureHandle (*createTexture2D)(uint16_t width, uint16_t height, uint16_t mips,
                                     uint32_t format, ColourSpace cs, Blob* data);

    // Destruction, main thread, of a valid handle this backend made.
    void (*destroyVertexBuffer)(uint16_t idx);
    void (*destroyIndexBuffer)(uint16_t idx);
    void (*destroyTexture)(uint16_t idx);
    void (*destroyFrameBuffer)(uint16_t idx);
};

// Installs the running renderer's backend (its init) or removes it (nullptr,
// its shutdown, before the device goes). Host-internal: renderers call it,
// and tests standing up a device.
void install(const Backend* backend);

// The installed backend's name, or nullptr when none is: for a renderer to
// check that the handles it is handed are its own.
const char* installedBackend();

} // namespace gpu
