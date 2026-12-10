// wgpu_gpu.cpp — wgpu's backend for the upload seam. See wgpu_gpu.h.
#include "render/wgpu/wgpu_gpu.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <new>
#include <vector>

#include <assetlib/mesh_asset.h>
#include <assetlib/texture_asset.h>

#include "render/gpu_backend.h"

namespace wgpugpu {
namespace {

// A blob is plain heap memory, the size in front: wgpu copies from it when a
// buffer or texture is made, so it is freed right after. Staging is malloc and
// memcpy, safe from any thread.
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

struct Texture2D {
    WGPUTexture texture = nullptr;
    WGPUTextureView view = nullptr;
};

struct State {
    std::mutex mu;
    WGPUDevice device = nullptr;
    WGPUQueue queue = nullptr;
    bool bc = false, etc2 = false, astc = false;
    Pool<VertexBuffer> vertices;
    Pool<IndexBuffer> indices;
    Pool<Texture2D> textures;
    uint32_t releasedAtClose = 0;
};
State g;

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
uint32_t blobSize(const gpu::Blob* b) {
    return reinterpret_cast<const BlobHeader*>(b)->size;
}

// A buffer made mapped and filled in place; its size a multiple of 4, as
// WebGPU asks of a mapped buffer (three 16-bit indices are 6 bytes).
WGPUBuffer filled(gpu::Blob* data, WGPUBufferUsage usage, const char* label) {
    const uint32_t n = header(data)->size;
    WGPUBufferDescriptor bd = WGPU_BUFFER_DESCRIPTOR_INIT;
    bd.label = WGPUStringView{label, WGPU_STRLEN};
    bd.usage = usage;
    bd.size = (uint64_t(n) + 3) & ~uint64_t(3);
    bd.mappedAtCreation = true;
    WGPUBuffer b = wgpuDeviceCreateBuffer(g.device, &bd);
    if (b) {
        void* dst = wgpuBufferGetMappedRange(b, 0, size_t(bd.size));
        if (dst) {
            std::memset(dst, 0, size_t(bd.size));
            std::memcpy(dst, payload(data), n);
        }
        wgpuBufferUnmap(b);
    }
    return b;
}

gpu::VertexBufferHandle createVertexBuffer(gpu::Blob* data, gpu::VertexFlags flags) {
    std::lock_guard<std::mutex> lk(g.mu);
    VertexBuffer vb;
    vb.flags = flags;
    vb.bytes = header(data)->size;
    vb.buffer = filled(data, WGPUBufferUsage_Vertex, "engine vertex buffer");
    freeBlob(data);
    if (!vb.buffer) return {};
    const uint16_t i = g.vertices.add(vb);
    if (i == gpu::kInvalidIdx) wgpuBufferRelease(vb.buffer);
    return {i};
}

gpu::IndexBufferHandle createIndexBuffer(gpu::Blob* data, gpu::IndexFormat fmt) {
    std::lock_guard<std::mutex> lk(g.mu);
    IndexBuffer ib;
    ib.use32 = fmt == gpu::IndexFormat::U32;
    ib.bytes = header(data)->size;
    ib.buffer = filled(data, WGPUBufferUsage_Index, "engine index buffer");
    freeBlob(data);
    if (!ib.buffer) return {};
    const uint16_t i = g.indices.add(ib);
    if (i == gpu::kInvalidIdx) wgpuBufferRelease(ib.buffer);
    return {i};
}

// The cooked format (assetlib::kTex*) as wgpu's, in the colour space asked
// for; Undefined when there is no such format (BC5 and EAC RG11 carry normals
// and have no sRGB variant).
WGPUTextureFormat wgpuFormat(uint32_t format, gpu::ColourSpace cs) {
    const bool s = cs == gpu::ColourSpace::Srgb;
    switch (format) {
        case assetlib::kTexRGBA8:    return s ? WGPUTextureFormat_RGBA8UnormSrgb : WGPUTextureFormat_RGBA8Unorm;
        case assetlib::kTexBC1:      return s ? WGPUTextureFormat_BC1RGBAUnormSrgb : WGPUTextureFormat_BC1RGBAUnorm;
        case assetlib::kTexBC3:      return s ? WGPUTextureFormat_BC3RGBAUnormSrgb : WGPUTextureFormat_BC3RGBAUnorm;
        case assetlib::kTexBC5:      return s ? WGPUTextureFormat_Undefined : WGPUTextureFormat_BC5RGUnorm;
        case assetlib::kTexBC7:      return s ? WGPUTextureFormat_BC7RGBAUnormSrgb : WGPUTextureFormat_BC7RGBAUnorm;
        case assetlib::kTexASTC4x4:  return s ? WGPUTextureFormat_ASTC4x4UnormSrgb : WGPUTextureFormat_ASTC4x4Unorm;
        case assetlib::kTexASTC6x6:  return s ? WGPUTextureFormat_ASTC6x6UnormSrgb : WGPUTextureFormat_ASTC6x6Unorm;
        case assetlib::kTexASTC8x8:  return s ? WGPUTextureFormat_ASTC8x8UnormSrgb : WGPUTextureFormat_ASTC8x8Unorm;
        case assetlib::kTexETC2:     return s ? WGPUTextureFormat_ETC2RGB8UnormSrgb : WGPUTextureFormat_ETC2RGB8Unorm;
        case assetlib::kTexETC2A:    return s ? WGPUTextureFormat_ETC2RGBA8UnormSrgb : WGPUTextureFormat_ETC2RGBA8Unorm;
        case assetlib::kTexEACRG11:  return s ? WGPUTextureFormat_Undefined : WGPUTextureFormat_EACRG11Unorm;
        default:                     return WGPUTextureFormat_Undefined;
    }
}

// Reported once per (format, colour space), as bgfx's backend does: a scene
// cooked for another target fails on every texture for one reason.
bool reportOnce(uint32_t key) {
    static std::mutex mu;
    static std::vector<uint32_t> seen;
    std::lock_guard<std::mutex> lk(mu);
    for (uint32_t k : seen) if (k == key) return false;
    seen.push_back(key);
    return true;
}

bool formatSupported(uint32_t format, gpu::ColourSpace cs) {
    const WGPUTextureFormat f = wgpuFormat(format, cs);
    bool ok = f != WGPUTextureFormat_Undefined;
    if (ok) {
        switch (format) {
            case assetlib::kTexBC1: case assetlib::kTexBC3:
            case assetlib::kTexBC5: case assetlib::kTexBC7:        ok = g.bc; break;
            case assetlib::kTexASTC4x4: case assetlib::kTexASTC6x6:
            case assetlib::kTexASTC8x8:                            ok = g.astc; break;
            case assetlib::kTexETC2: case assetlib::kTexETC2A:
            case assetlib::kTexEACRG11:                            ok = g.etc2; break;
            default: break;
        }
    }
    if (!ok) {
        const uint32_t key = format | (cs == gpu::ColourSpace::Srgb ? 0x80000000u : 0u);
        if (reportOnce(key))
            std::printf("[gpu] wgpu: %s%s cannot be uploaded on this device — %s\n",
                        format <= assetlib::kTexEACRG11 ? assetlib::texFormatName(format) : "an unknown format",
                        cs == gpu::ColourSpace::Srgb ? " (sRGB)" : "",
                        f == WGPUTextureFormat_Undefined
                            ? "no such format in this colour space"
                            : "the device has no compression feature for it; re-cook for this target");
    }
    return ok;
}

gpu::TextureHandle createTexture2D(uint16_t width, uint16_t height, uint16_t mips, uint32_t format,
                                   gpu::ColourSpace cs, gpu::Blob* data) {
    // Unlike bgfx's, a refusal here frees the blob: it is the backend's own
    // memory. Callers still ask formatSupported first (gpu.h).
    const uint32_t bytes = header(data)->size;
    const assetlib::TexBlockDims blk = assetlib::texBlockDims(format);
    if (!formatSupported(format, cs) || !gpu::textureSizeMatches(width, height, mips, format, bytes)
        || width % blk.w != 0 || height % blk.h != 0) {
        // WebGPU asks a compressed texture's size to be whole blocks.
        std::printf("[gpu] wgpu: refused a %ux%u %s texture (%u bytes, %u mips)\n", width, height,
                    format <= assetlib::kTexEACRG11 ? assetlib::texFormatName(format) : "unknown",
                    bytes, mips);
        freeBlob(data);
        return {};
    }
    uint32_t levels = 1;
    if (mips > 1)
        for (uint32_t m = width > height ? width : height; m > 1; m /= 2) ++levels;

    std::lock_guard<std::mutex> lk(g.mu);
    WGPUTextureDescriptor td = WGPU_TEXTURE_DESCRIPTOR_INIT;
    td.label = WGPUStringView{"engine texture", WGPU_STRLEN};
    td.usage = WGPUTextureUsage_TextureBinding | WGPUTextureUsage_CopyDst;
    td.size = {width, height, 1};
    td.format = wgpuFormat(format, cs);
    td.mipLevelCount = levels;
    Texture2D t;
    t.texture = wgpuDeviceCreateTexture(g.device, &td);
    if (!t.texture) {
        freeBlob(data);
        return {};
    }
    // Each level from its offset in the payload, mip 0 first, as cooked.
    size_t at = 0;
    uint32_t w = width, h = height;
    for (uint32_t level = 0; level < levels; ++level) {
        const uint32_t bw = (w + blk.w - 1) / blk.w, bh = (h + blk.h - 1) / blk.h;
        const size_t n = assetlib::texMipBytes(format, w, h);
        WGPUTexelCopyTextureInfo dst = WGPU_TEXEL_COPY_TEXTURE_INFO_INIT;
        dst.texture = t.texture;
        dst.mipLevel = level;
        WGPUTexelCopyBufferLayout layout = WGPU_TEXEL_COPY_BUFFER_LAYOUT_INIT;
        layout.bytesPerRow = bw * blk.bytes;
        layout.rowsPerImage = bh;
        // A level smaller than a block is copied as the whole block it is.
        const WGPUExtent3D extent = {bw * blk.w, bh * blk.h, 1};
        wgpuQueueWriteTexture(g.queue, &dst, payload(data) + at, n, &layout, &extent);
        at += n;
        w = w > 1 ? w / 2 : 1;
        h = h > 1 ? h / 2 : 1;
    }
    freeBlob(data);
    t.view = wgpuTextureCreateView(t.texture, nullptr);
    const uint16_t i = t.view ? g.textures.add(t) : gpu::kInvalidIdx;
    if (i == gpu::kInvalidIdx) {
        if (t.view) wgpuTextureViewRelease(t.view);
        wgpuTextureRelease(t.texture);
    }
    return {i};
}

void destroyVertexBuffer(uint16_t i) {
    std::lock_guard<std::mutex> lk(g.mu);
    VertexBuffer v;
    if (g.vertices.take(i, v)) wgpuBufferRelease(v.buffer);
}
void destroyIndexBuffer(uint16_t i) {
    std::lock_guard<std::mutex> lk(g.mu);
    IndexBuffer v;
    if (g.indices.take(i, v)) wgpuBufferRelease(v.buffer);
}
void destroyTexture(uint16_t i) {
    std::lock_guard<std::mutex> lk(g.mu);
    Texture2D t;
    if (g.textures.take(i, t)) {
        wgpuTextureViewRelease(t.view);
        wgpuTextureRelease(t.texture);
    }
}
// The wgpu renderer makes its targets itself; the seam's frame buffers are
// bgfx's, and none is ever handed out here.
void destroyFrameBuffer(uint16_t) {}

const gpu::Backend kWgpu = {
    "wgpu",
    copyBlob, allocBlob, adoptBlob, blobData, blobSize,
    createVertexBuffer, createIndexBuffer,
    formatSupported, createTexture2D,
    destroyVertexBuffer, destroyIndexBuffer, destroyTexture, destroyFrameBuffer,
};

}  // namespace

bool open(WGPUDevice device, WGPUQueue queue) {
    {
        std::lock_guard<std::mutex> lk(g.mu);
        if (g.device) return false;
        g.device = device;
        g.queue = queue;
        g.bc = wgpuDeviceHasFeature(device, WGPUFeatureName_TextureCompressionBC);
        g.etc2 = wgpuDeviceHasFeature(device, WGPUFeatureName_TextureCompressionETC2);
        g.astc = wgpuDeviceHasFeature(device, WGPUFeatureName_TextureCompressionASTC);
    }
    gpu::install(&kWgpu);
    return true;
}

void close(WGPUDevice device) {
    {
        std::lock_guard<std::mutex> lk(g.mu);
        if (!device || g.device != device) return;
    }
    if (gpu::installedBackend() == kWgpu.name) gpu::install(nullptr);
    std::lock_guard<std::mutex> lk(g.mu);
    uint32_t released = 0;
    for (size_t i = 0; i < g.vertices.slots.size(); ++i)
        if (g.vertices.live[i]) { wgpuBufferRelease(g.vertices.slots[i].buffer); ++released; }
    for (size_t i = 0; i < g.indices.slots.size(); ++i)
        if (g.indices.live[i]) { wgpuBufferRelease(g.indices.slots[i].buffer); ++released; }
    for (size_t i = 0; i < g.textures.slots.size(); ++i)
        if (g.textures.live[i]) {
            wgpuTextureViewRelease(g.textures.slots[i].view);
            wgpuTextureRelease(g.textures.slots[i].texture);
            ++released;
        }
    g.releasedAtClose = released;
    g.vertices = {};
    g.indices = {};
    g.textures = {};
    g.device = nullptr;
    g.queue = nullptr;
}

VertexBuffer vertexBuffer(WGPUDevice device, gpu::VertexBufferHandle h) {
    if (!h.valid() || gpu::installedBackend() != kWgpu.name) return {};
    std::lock_guard<std::mutex> lk(g.mu);
    if (!device || device != g.device) return {};
    const VertexBuffer* v = g.vertices.get(h.idx);
    return v ? *v : VertexBuffer{};
}
IndexBuffer indexBuffer(WGPUDevice device, gpu::IndexBufferHandle h) {
    if (!h.valid() || gpu::installedBackend() != kWgpu.name) return {};
    std::lock_guard<std::mutex> lk(g.mu);
    if (!device || device != g.device) return {};
    const IndexBuffer* v = g.indices.get(h.idx);
    return v ? *v : IndexBuffer{};
}
gpu::TextureHandle adoptTexture(WGPUDevice device, WGPUTexture texture, WGPUTextureView view) {
    if (!texture || !view || gpu::installedBackend() != kWgpu.name) return {};
    std::lock_guard<std::mutex> lk(g.mu);
    if (!device || device != g.device) return {};
    const uint16_t i = g.textures.add(Texture2D{texture, view});
    return {i};
}
WGPUTextureView textureView(WGPUDevice device, gpu::TextureHandle h) {
    if (!h.valid() || gpu::installedBackend() != kWgpu.name) return nullptr;
    std::lock_guard<std::mutex> lk(g.mu);
    if (!device || device != g.device) return nullptr;
    const Texture2D* t = g.textures.get(h.idx);
    return t ? t->view : nullptr;
}

uint32_t releasedAtLastClose() {
    std::lock_guard<std::mutex> lk(g.mu);
    return g.releasedAtClose;
}

uint32_t liveResources() {
    std::lock_guard<std::mutex> lk(g.mu);
    return g.vertices.count() + g.indices.count() + g.textures.count();
}

}  // namespace wgpugpu

// A cooked vertex attribute (one VF_* bit) as wgpu's vertex format.
WGPUVertexFormat wgpugpu::vertexFormat(uint32_t attribute) {
    for (const auto& a : assetlib::kVertexAttributes) {
        if (a.flag != attribute) continue;
        if (a.type == assetlib::kAttrUnorm8) return WGPUVertexFormat_Unorm8x4;
        if (a.type == assetlib::kAttrUint8)  return WGPUVertexFormat_Uint8x4;
        return a.components == 2 ? WGPUVertexFormat_Float32x2
             : a.components == 3 ? WGPUVertexFormat_Float32x3 : WGPUVertexFormat_Float32x4;
    }
    return WGPUVertexFormat_Float32x4;
}
