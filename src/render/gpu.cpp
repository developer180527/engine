// ── gpu — the asset path's upload seam, dispatched to the running renderer ──
// gpu.h's functions, answered by whichever backend the running renderer
// installed (render/gpu_backend.h): bgfx's (gpu_bgfx.cpp), wgpu's
// (wgpu/wgpu_gpu.cpp). With none installed there is no device, and this file
// gives the headless answers itself: null staging, invalid handles, no-op
// destroys. It names no graphics API, so the server build links it as is.
#include "render/gpu.h"
#include "render/gpu_backend.h"

#include <atomic>

#include <assetlib/texture_asset.h>

namespace gpu {
namespace {
// Read on loader workers (staging, the format query) while the main thread may
// be installing or removing it: atomic, so a worker sees a backend or none.
std::atomic<const Backend*> g_backend{nullptr};
}  // namespace

void install(const Backend* backend) { g_backend.store(backend); }
const char* installedBackend() {
    const Backend* b = g_backend.load();
    return b ? b->name : nullptr;
}
bool deviceAvailable() { return g_backend.load() != nullptr; }

// ── Staging ─────────────────────────────────────────────────────────────────
// Null with no backend: a headless process spends no copy on a payload it will
// never upload.
Blob* copy(const void* data, uint32_t bytes) {
    const Backend* b = g_backend.load();
    if (!b || data == nullptr || bytes == 0) return nullptr;
    return b->copy(data, bytes);
}
Blob* alloc(uint32_t bytes) {
    const Backend* b = g_backend.load();
    if (!b || bytes == 0) return nullptr;
    return b->alloc(bytes);
}
Blob* adopt(void* data, uint32_t bytes, ReleaseFn release, void* user) {
    const Backend* b = g_backend.load();
    if (!b || data == nullptr || bytes == 0) {
        if (release) release(data, user);
        return nullptr;
    }
    return b->adopt(data, bytes, release, user);
}
Blob* adopt(std::vector<uint8_t>&& bytes) {
    if (bytes.empty() || !g_backend.load()) {   // nothing staged: freed with the caller's
        std::vector<uint8_t>().swap(bytes);
        return nullptr;
    }
    auto* held = new std::vector<uint8_t>(std::move(bytes));
    return adopt(held->data(), uint32_t(held->size()),
                 [](void*, void* user) { delete static_cast<std::vector<uint8_t>*>(user); }, held);
}
void* blobData(Blob* blob) {
    const Backend* b = g_backend.load();
    return (b && blob) ? b->blobData(blob) : nullptr;
}
uint32_t blobSize(const Blob* blob) {
    const Backend* b = g_backend.load();
    return (b && blob) ? b->blobSize(blob) : 0u;
}

// ── Creation ────────────────────────────────────────────────────────────────
VertexBufferHandle createVertexBuffer(Blob* data, VertexFlags flags) {
    const Backend* b = g_backend.load();
    if (!b || !data) return {};
    return b->createVertexBuffer(data, flags);
}
IndexBufferHandle createIndexBuffer(Blob* data, IndexFormat fmt) {
    const Backend* b = g_backend.load();
    if (!b || !data) return {};
    return b->createIndexBuffer(data, fmt);
}
bool textureFormatSupported(uint32_t format, ColourSpace cs) {
    const Backend* b = g_backend.load();
    return b && b->textureFormatSupported(format, cs);
}
TextureHandle createTexture2D(uint16_t width, uint16_t height, uint16_t mips,
                              uint32_t format, ColourSpace cs, Blob* data) {
    const Backend* b = g_backend.load();
    if (!b || !data) return {};
    return b->createTexture2D(width, height, mips, format, cs, data);
}

// A pure function of the header, the same for every backend: the cooked
// format's own block geometry (assetlib/texture_asset.h), each mip down to
// 1x1 when there is more than one. It is what both backends read: bgfx works
// the size out itself, and wgpu writes each mip from these offsets.
bool textureSizeMatches(uint32_t width, uint32_t height, uint32_t mips,
                        uint32_t format, size_t bytes) {
    if (width == 0 || height == 0 || width > 0xFFFF || height > 0xFFFF) return false;
    if (format > assetlib::kTexEACRG11) return false;
    size_t need = 0;
    uint32_t w = width, h = height;
    for (;;) {
        need += assetlib::texMipBytes(format, w, h);
        if (mips <= 1 || (w == 1 && h == 1)) break;
        w = w > 1 ? w / 2 : 1;
        h = h > 1 ? h / 2 : 1;
    }
    return need == bytes;
}

// ── Destruction ─────────────────────────────────────────────────────────────
// Each nulls the handle. With no backend the handle's device is gone (it
// freed everything it owned), so skipping is correct rather than a leak.
void destroy(VertexBufferHandle& h) {
    const Backend* b = g_backend.load();
    if (h.valid() && b) b->destroyVertexBuffer(h.idx);
    h.idx = kInvalidIdx;
}
void destroy(IndexBufferHandle& h) {
    const Backend* b = g_backend.load();
    if (h.valid() && b) b->destroyIndexBuffer(h.idx);
    h.idx = kInvalidIdx;
}
void destroy(TextureHandle& h) {
    const Backend* b = g_backend.load();
    if (h.valid() && b) b->destroyTexture(h.idx);
    h.idx = kInvalidIdx;
}
void destroy(FrameBufferHandle& h) {
    const Backend* b = g_backend.load();
    if (h.valid() && b) b->destroyFrameBuffer(h.idx);
    h.idx = kInvalidIdx;
}

} // namespace gpu
