// librhi_gpu.cpp — librhi's backend for the upload seam. See librhi_gpu.h.
#include "render/librhi/librhi_gpu.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <vector>

#include <assetlib/texture_asset.h>

#include "render/gpu_backend.h"

namespace librhigpu {
namespace {

// A blob is plain heap memory, the size in front: it is copied into a staging
// buffer when a buffer or texture is made, so it is freed right after.
// Staging is malloc and memcpy, safe from any thread.
struct BlobHeader {
    uint32_t size;
    uint32_t pad[3];   // the payload 16-byte aligned
};
BlobHeader* header(gpu::Blob* b) { return reinterpret_cast<BlobHeader*>(b); }
uint8_t* payload(gpu::Blob* b) { return reinterpret_cast<uint8_t*>(b) + sizeof(BlobHeader); }
void freeBlob(gpu::Blob* b) { std::free(b); }

// A pool of one kind: slots, the free ones reused, at most 65 535 (the seam's
// handles are 16-bit, kInvalidIdx the last).
template <class T>
struct Pool {
    std::vector<T> slots;
    std::vector<bool> live;
    std::vector<uint16_t> free;
    uint16_t add(const T& v) {
        if (!free.empty()) {
            const uint16_t i = free.back();
            free.pop_back();
            slots[i] = v;
            live[i] = true;
            return i;
        }
        if (slots.size() >= gpu::kInvalidIdx) return gpu::kInvalidIdx;
        slots.push_back(v);
        live.push_back(true);
        return uint16_t(slots.size() - 1);
    }
    const T* get(uint16_t i) const { return i < slots.size() && live[i] ? &slots[i] : nullptr; }
    bool take(uint16_t i, T& out) {
        if (i >= slots.size() || !live[i]) return false;
        out = slots[i];
        slots[i] = {};
        live[i] = false;
        free.push_back(i);
        return true;
    }
    uint32_t count() const {
        uint32_t n = 0;
        for (bool l : live) n += l;
        return n;
    }
};

struct State {
    std::mutex mu;
    RhiDevice* device = nullptr;
    Pool<VertexBuffer> vertices;
    Pool<IndexBuffer> indices;
    Pool<RhiTexture> textures;
    uint32_t failed = 0;
    uint32_t releasedAtClose = 0;
};
State g;

template <class T> T desc() {
    T d{};
    d.struct_size = uint32_t(sizeof(T));
    return d;
}

gpu::Blob* copyBlob(const void* data, uint32_t bytes) {
    void* m = std::malloc(sizeof(BlobHeader) + bytes);
    if (!m) return nullptr;
    auto* b = static_cast<gpu::Blob*>(m);
    header(b)->size = bytes;
    std::memcpy(payload(b), data, bytes);
    return b;
}
gpu::Blob* allocBlob(uint32_t bytes) {
    void* m = std::malloc(sizeof(BlobHeader) + bytes);
    if (!m) return nullptr;
    auto* b = static_cast<gpu::Blob*>(m);
    header(b)->size = bytes;
    return b;
}
// The payload is written into the device's buffer at once, so the caller's
// bytes are copied and released here.
gpu::Blob* adoptBlob(void* data, uint32_t bytes, gpu::ReleaseFn release, void* user) {
    gpu::Blob* b = copyBlob(data, bytes);
    if (release) release(data, user);
    return b;
}
void* blobData(gpu::Blob* b) { return payload(b); }
uint32_t blobSize(const gpu::Blob* b) { return reinterpret_cast<const BlobHeader*>(b)->size; }

void failed(const char* what) {
    ++g.failed;
    std::printf("[gpu] librhi: %s: %s\n", what, rhiGetLastErrorMessage());
}

// A staging buffer of `bytes`, mapped; zero on failure. The caller fills it.
RhiBuffer staging(RhiDevice* device, uint64_t bytes, uint8_t** mapped) {
    RhiBufferDesc bd = desc<RhiBufferDesc>();
    bd.usage = RHI_BUFFER_USAGE_COPY_SRC;
    bd.size = bytes;
    bd.memory = RHI_MEMORY_UPLOAD;
    bd.debug_name = "engine upload staging";
    RhiBuffer b{};
    if (rhiCreateBuffer(device, &bd, &b) != RHI_SUCCESS) return RhiBuffer{};
    *mapped = static_cast<uint8_t*>(rhiMapBuffer(device, b));
    if (!*mapped) {
        rhiDestroyBuffer(device, b);
        return RhiBuffer{};
    }
    return b;
}

// Submits a list that copies from `stage`, then releases `stage`: librhi
// keeps it alive until the copy has run.
bool submit(RhiDevice* device, RhiCommandList* cl, RhiBuffer stage) {
    RhiSubmitDesc sub = desc<RhiSubmitDesc>();
    sub.queue = RHI_QUEUE_GRAPHICS;
    sub.lists = &cl;
    sub.list_count = 1;
    const bool ok = rhiQueueSubmit(device, &sub) != 0;
    rhiDestroyBuffer(device, stage);
    return ok;
}

// A device-local buffer holding the blob (freed), its size rounded up to 4.
RhiBuffer filledBuffer(gpu::Blob* data, uint32_t usage, const char* name) {
    const uint32_t n = header(data)->size;
    const uint64_t size = (uint64_t(n) + 3) & ~uint64_t(3);
    RhiBufferDesc bd = desc<RhiBufferDesc>();
    bd.usage = usage | RHI_BUFFER_USAGE_COPY_DST;
    bd.size = size ? size : 4;
    bd.memory = RHI_MEMORY_DEVICE_LOCAL;
    bd.debug_name = name;
    RhiBuffer b{};
    uint8_t* mapped = nullptr;
    RhiBuffer stage{};
    RhiCommandList* cl = nullptr;
    if (rhiCreateBuffer(g.device, &bd, &b) != RHI_SUCCESS) { failed("a buffer could not be made"); goto done; }
    stage = staging(g.device, bd.size, &mapped);
    if (!stage.generation) { failed("no staging buffer"); goto drop; }
    std::memset(mapped, 0, size_t(bd.size));
    std::memcpy(mapped, payload(data), n);
    rhiFlushBuffer(g.device, stage, 0, UINT64_MAX);
    cl = rhiBeginCommandList(g.device, RHI_QUEUE_GRAPHICS);
    if (!cl) { rhiDestroyBuffer(g.device, stage); failed("no command list"); goto drop; }
    rhiCmdCopyBuffer(cl, b, 0, stage, 0, bd.size);
    if (!submit(g.device, cl, stage)) { failed("the upload could not be submitted"); goto drop; }
    goto done;
drop:
    rhiDestroyBuffer(g.device, b);
    b = {};
done:
    freeBlob(data);
    return b;
}

gpu::VertexBufferHandle createVertexBuffer(gpu::Blob* data, gpu::VertexFlags flags) {
    std::lock_guard<std::mutex> lk(g.mu);
    VertexBuffer vb;
    vb.flags = flags;
    vb.bytes = header(data)->size;
    // Pulled by index in the vertex shader: a storage buffer.
    vb.buffer = filledBuffer(data, RHI_BUFFER_USAGE_STORAGE, "engine vertices");
    if (!vb.buffer.generation) return {};
    const uint16_t i = g.vertices.add(vb);
    if (i == gpu::kInvalidIdx) rhiDestroyBuffer(g.device, vb.buffer);
    return {i};
}

gpu::IndexBufferHandle createIndexBuffer(gpu::Blob* data, gpu::IndexFormat fmt) {
    std::lock_guard<std::mutex> lk(g.mu);
    IndexBuffer ib;
    ib.use32 = fmt == gpu::IndexFormat::U32;
    ib.bytes = header(data)->size;
    ib.buffer = filledBuffer(data, RHI_BUFFER_USAGE_INDEX, "engine indices");
    if (!ib.buffer.generation) return {};
    const uint16_t i = g.indices.add(ib);
    if (i == gpu::kInvalidIdx) rhiDestroyBuffer(g.device, ib.buffer);
    return {i};
}

// The cooked format (assetlib::kTex*) as librhi's, in the colour space asked
// for; RHI_FORMAT_UNKNOWN when librhi has none (BC5 has no sRGB variant;
// librhi has no ASTC or ETC2, which are mobile formats).
RhiFormat rhiFormat(uint32_t format, gpu::ColourSpace cs) {
    const bool s = cs == gpu::ColourSpace::Srgb;
    switch (format) {
        case assetlib::kTexRGBA8: return s ? RHI_FORMAT_RGBA8_SRGB : RHI_FORMAT_RGBA8_UNORM;
        case assetlib::kTexBC1:   return s ? RHI_FORMAT_BC1_SRGB : RHI_FORMAT_BC1_UNORM;
        case assetlib::kTexBC3:   return s ? RHI_FORMAT_BC3_SRGB : RHI_FORMAT_BC3_UNORM;
        case assetlib::kTexBC5:   return s ? RHI_FORMAT_UNKNOWN : RHI_FORMAT_BC5_UNORM;
        case assetlib::kTexBC7:   return s ? RHI_FORMAT_BC7_SRGB : RHI_FORMAT_BC7_UNORM;
        default:                  return RHI_FORMAT_UNKNOWN;
    }
}

// Reported once per (format, colour space), as the other backends do: a
// scene cooked for another target fails on every texture for one reason.
bool reportOnce(uint32_t key) {
    static std::mutex mu;
    static std::vector<uint32_t> seen;
    std::lock_guard<std::mutex> lk(mu);
    for (uint32_t k : seen) if (k == key) return false;
    seen.push_back(key);
    return true;
}

bool formatSupported(uint32_t format, gpu::ColourSpace cs) {
    const RhiFormat f = rhiFormat(format, cs);
    RhiDevice* device = nullptr;
    {
        std::lock_guard<std::mutex> lk(g.mu);
        device = g.device;
    }
    const bool ok = device && f != RHI_FORMAT_UNKNOWN
                    && (rhiGetFormatSupport(device, f) & RHI_FORMAT_SUPPORT_SAMPLED);
    if (!ok) {
        const uint32_t key = format | (cs == gpu::ColourSpace::Srgb ? 0x80000000u : 0u);
        if (reportOnce(key))
            std::printf("[gpu] librhi: %s%s cannot be uploaded on this device — %s\n",
                        format <= assetlib::kTexEACRG11 ? assetlib::texFormatName(format) : "an unknown format",
                        cs == gpu::ColourSpace::Srgb ? " (sRGB)" : "",
                        f == RHI_FORMAT_UNKNOWN ? "librhi has no such format in this colour space"
                                                  : "the device cannot sample it; re-cook for this target");
    }
    return ok;
}

uint64_t align(uint64_t v, uint64_t a) { return (v + a - 1) / a * a; }

}  // namespace

RhiTexture uploadTexture(RhiDevice* device, uint32_t width, uint32_t height, uint32_t mips, uint32_t format,
                         gpu::ColourSpace cs, const void* bytes, size_t size, const char* name) {
    auto fail = [&](const char* what) {
        std::printf("[gpu] librhi: %s: %s\n", what, rhiGetLastErrorMessage());
        return RhiTexture{};
    };
    const RhiFormat fmt = rhiFormat(format, cs);
    if (!device || fmt == RHI_FORMAT_UNKNOWN || !(rhiGetFormatSupport(device, fmt) & RHI_FORMAT_SUPPORT_SAMPLED)
        || !width || !height || !gpu::textureSizeMatches(width, height, mips, format, size))
        return RhiTexture{};
    const assetlib::TexBlockDims blk = assetlib::texBlockDims(format);
    uint32_t levels = 1;
    if (mips > 1)
        for (uint32_t m = width > height ? width : height; m > 1; m /= 2) ++levels;

    // Each level's rows 256 bytes apart, each level at a 512-byte offset:
    // what librhi asks of a buffer-to-texture copy.
    struct Level { uint64_t at; uint32_t pitch, rows, w, h; size_t src, bytes; };
    std::vector<Level> lv;
    uint64_t total = 0;
    size_t src = 0;
    for (uint32_t level = 0, w = width, h = height; level < levels; ++level) {
        const uint32_t bw = (w + blk.w - 1) / blk.w, bh = (h + blk.h - 1) / blk.h;
        Level l{align(total, 512), uint32_t(align(uint64_t(bw) * blk.bytes, 256)), bh, w, h, src,
                assetlib::texMipBytes(format, w, h)};
        lv.push_back(l);
        total = l.at + uint64_t(l.pitch) * bh;
        src += l.bytes;
        w = w > 1 ? w / 2 : 1;
        h = h > 1 ? h / 2 : 1;
    }

    RhiTextureDesc td = desc<RhiTextureDesc>();
    td.dimension = RHI_TEXTURE_2D;
    td.format = fmt;
    td.width = width;
    td.height = height;
    td.mip_levels = levels;
    td.usage = RHI_TEXTURE_USAGE_SAMPLED | RHI_TEXTURE_USAGE_COPY_DST;
    td.debug_name = name;
    RhiTexture t{};
    if (rhiCreateTexture(device, &td, &t) != RHI_SUCCESS) return fail("a texture could not be made");
    uint8_t* mapped = nullptr;
    const RhiBuffer stage = staging(device, total, &mapped);
    RhiCommandList* cl = stage.generation ? rhiBeginCommandList(device, RHI_QUEUE_GRAPHICS) : nullptr;
    if (!cl) {
        if (stage.generation) rhiDestroyBuffer(device, stage);
        rhiDestroyTexture(device, t);
        return fail(stage.generation ? "no command list" : "no staging buffer");
    }
    const auto* in = static_cast<const uint8_t*>(bytes);
    for (const Level& l : lv) {
        const uint32_t rowBytes = uint32_t(l.bytes / l.rows);
        for (uint32_t r = 0; r < l.rows; ++r)
            std::memcpy(mapped + l.at + uint64_t(r) * l.pitch, in + l.src + size_t(r) * rowBytes, rowBytes);
    }
    rhiFlushBuffer(device, stage, 0, UINT64_MAX);
    RhiTransition toCopy{};
    toCopy.texture = t;
    toCopy.layout = RHI_LAYOUT_COPY_DST;
    toCopy.discard = 1;
    rhiCmdTransition(cl, &toCopy, 1);
    for (uint32_t level = 0; level < levels; ++level) {
        RhiTextureRegion region = desc<RhiTextureRegion>();
        region.mip = level;
        region.width = lv[level].w;
        region.height = lv[level].h;
        region.depth = 1;
        region.layer_count = 1;
        rhiCmdCopyBufferToTexture(cl, t, &region, stage, lv[level].at, lv[level].pitch);
    }
    // The list returns the texture to its home layout, SHADER_READ.
    if (!submit(device, cl, stage)) {
        rhiDestroyTexture(device, t);
        return fail("the upload could not be submitted");
    }
    return t;
}

namespace {

gpu::TextureHandle createTexture2D(uint16_t width, uint16_t height, uint16_t mips, uint32_t format,
                                   gpu::ColourSpace cs, gpu::Blob* data) {
    // A refusal here frees the blob: it is the backend's own memory. Callers
    // still ask formatSupported first (gpu.h).
    const uint32_t bytes = header(data)->size;
    if (!formatSupported(format, cs) || !gpu::textureSizeMatches(width, height, mips, format, bytes)) {
        std::printf("[gpu] librhi: refused a %ux%u %s texture (%u bytes, %u mips)\n", width, height,
                    format <= assetlib::kTexEACRG11 ? assetlib::texFormatName(format) : "unknown",
                    bytes, mips);
        freeBlob(data);
        return {};
    }
    std::lock_guard<std::mutex> lk(g.mu);
    const RhiTexture t = uploadTexture(g.device, width, height, mips, format, cs, payload(data), bytes,
                                       "engine texture");
    freeBlob(data);
    if (!t.generation) {
        ++g.failed;
        return {};
    }
    const uint16_t i = g.textures.add(t);
    if (i == gpu::kInvalidIdx) rhiDestroyTexture(g.device, t);
    return {i};
}

void destroyVertexBuffer(uint16_t i) {
    std::lock_guard<std::mutex> lk(g.mu);
    VertexBuffer v;
    if (g.vertices.take(i, v)) rhiDestroyBuffer(g.device, v.buffer);
}
void destroyIndexBuffer(uint16_t i) {
    std::lock_guard<std::mutex> lk(g.mu);
    IndexBuffer v;
    if (g.indices.take(i, v)) rhiDestroyBuffer(g.device, v.buffer);
}
void destroyTexture(uint16_t i) {
    std::lock_guard<std::mutex> lk(g.mu);
    RhiTexture t;
    if (g.textures.take(i, t)) rhiDestroyTexture(g.device, t);
}
// The librhi renderer makes its targets itself; the seam's frame buffers are
// bgfx's, and none is ever handed out here.
void destroyFrameBuffer(uint16_t) {}

const gpu::Backend kLibrhi = {
    "librhi",
    copyBlob, allocBlob, adoptBlob, blobData, blobSize,
    createVertexBuffer, createIndexBuffer,
    formatSupported, createTexture2D,
    destroyVertexBuffer, destroyIndexBuffer, destroyTexture, destroyFrameBuffer,
};

bool ours(RhiDevice* device) {
    return device && device == g.device && gpu::installedBackend() == kLibrhi.name;
}

}  // namespace

bool open(RhiDevice* device) {
    {
        std::lock_guard<std::mutex> lk(g.mu);
        // Another renderer's backend in the seam (a test's first renderer)
        // stays: its handles are live.
        if (g.device || !device || gpu::installedBackend()) return false;
        g.device = device;
        g.failed = 0;
    }
    gpu::install(&kLibrhi);
    return true;
}

void close(RhiDevice* device) {
    {
        std::lock_guard<std::mutex> lk(g.mu);
        if (!device || g.device != device) return;
    }
    if (gpu::installedBackend() == kLibrhi.name) gpu::install(nullptr);
    std::lock_guard<std::mutex> lk(g.mu);
    uint32_t released = 0;
    for (size_t i = 0; i < g.vertices.slots.size(); ++i)
        if (g.vertices.live[i]) { rhiDestroyBuffer(device, g.vertices.slots[i].buffer); ++released; }
    for (size_t i = 0; i < g.indices.slots.size(); ++i)
        if (g.indices.live[i]) { rhiDestroyBuffer(device, g.indices.slots[i].buffer); ++released; }
    for (size_t i = 0; i < g.textures.slots.size(); ++i)
        if (g.textures.live[i]) { rhiDestroyTexture(device, g.textures.slots[i]); ++released; }
    g.releasedAtClose = released;
    g.vertices = {};
    g.indices = {};
    g.textures = {};
    g.device = nullptr;
}

VertexBuffer vertexBuffer(RhiDevice* device, gpu::VertexBufferHandle h) {
    if (!h.valid()) return {};
    std::lock_guard<std::mutex> lk(g.mu);
    if (!ours(device)) return {};
    const VertexBuffer* v = g.vertices.get(h.idx);
    return v ? *v : VertexBuffer{};
}
IndexBuffer indexBuffer(RhiDevice* device, gpu::IndexBufferHandle h) {
    if (!h.valid()) return {};
    std::lock_guard<std::mutex> lk(g.mu);
    if (!ours(device)) return {};
    const IndexBuffer* v = g.indices.get(h.idx);
    return v ? *v : IndexBuffer{};
}
RhiTexture texture(RhiDevice* device, gpu::TextureHandle h) {
    if (!h.valid()) return {};
    std::lock_guard<std::mutex> lk(g.mu);
    if (!ours(device)) return {};
    const RhiTexture* t = g.textures.get(h.idx);
    return t ? *t : RhiTexture{};
}

gpu::TextureHandle adoptTexture(RhiDevice* device, RhiTexture t) {
    if (!t.generation) return {};
    std::lock_guard<std::mutex> lk(g.mu);
    if (!ours(device)) return {};
    const uint16_t i = g.textures.add(t);
    return i == gpu::kInvalidIdx ? gpu::TextureHandle{} : gpu::TextureHandle{i};
}

uint32_t liveResources() {
    std::lock_guard<std::mutex> lk(g.mu);
    return g.vertices.count() + g.indices.count() + g.textures.count();
}
uint32_t failedUploads() {
    std::lock_guard<std::mutex> lk(g.mu);
    return g.failed;
}
uint32_t releasedAtLastClose() {
    std::lock_guard<std::mutex> lk(g.mu);
    return g.releasedAtClose;
}

}  // namespace librhigpu
