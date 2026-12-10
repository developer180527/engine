// ── gpu_bgfx — bgfx's backend for the asset path's upload seam ──────────────
// The forward-bgfx renderer installs it (render/gpu_backend.h) when its device
// is up and removes it before the device goes; gpu.cpp dispatches to it in
// between. The guards on "is there a device" are the dispatcher's.
#include "render/gpu.h"
#include "render/gpu_backend.h"
#include "render/gpu_bgfx.h"

#include <atomic>
#include <cstdio>
#include <map>
#include <mutex>
#include <set>

#include <assetlib/mesh_asset.h>
#include <bgfx/bgfx.h>

#include "render/cooked_texture.h"   // cookedTexBgfxFormat
#include "render/skinned_vertex.h"
#include "render/vertex.h"

namespace gpu {
namespace {


const bgfx::Memory* mem(Blob* b) { return reinterpret_cast<const bgfx::Memory*>(b); }
Blob* blob(const bgfx::Memory* m) {
    return reinterpret_cast<Blob*>(const_cast<bgfx::Memory*>(m));
}

// ── Vertex layouts, from the cooked flags, in the one file allowed to name a
// backend (WO-146). Built once per flag set: the engine has a handful.
const bgfx::VertexLayout& layoutForFlags(VertexFlags flags) {
    static std::mutex mu;
    static std::map<VertexFlags, bgfx::VertexLayout> made;
    std::lock_guard<std::mutex> lk(mu);
    if (const auto it = made.find(flags); it != made.end()) return it->second;
    bgfx::VertexLayout v;
    v.begin();
    for (const auto& a : assetlib::kVertexAttributes) {
        if (!(flags & a.flag)) continue;
        bgfx::Attrib::Enum attr = bgfx::Attrib::Count;
        switch (a.flag) {
            case assetlib::VF_POSITION: attr = bgfx::Attrib::Position;  break;
            case assetlib::VF_NORMAL:   attr = bgfx::Attrib::Normal;    break;
            case assetlib::VF_TANGENT:  attr = bgfx::Attrib::Tangent;   break;
            case assetlib::VF_UV0:      attr = bgfx::Attrib::TexCoord0; break;
            case assetlib::VF_UV1:      attr = bgfx::Attrib::TexCoord1; break;
            case assetlib::VF_COLOR:    attr = bgfx::Attrib::Color0;    break;
            case assetlib::VF_JOINTS:   attr = bgfx::Attrib::Indices;   break;
            case assetlib::VF_WEIGHTS:  attr = bgfx::Attrib::Weight;    break;
        }
        const bgfx::AttribType::Enum type = a.type == assetlib::kAttrFloat32
                                                ? bgfx::AttribType::Float : bgfx::AttribType::Uint8;
        // Every 8-bit attribute is read normalized, the joint indices too:
        // bgfx's skinning shaders scale them back by 255, as they always have.
        v.add(attr, uint8_t(a.components), type, a.type != assetlib::kAttrFloat32);
    }
    v.end();
    return made.emplace(flags, v).first->second;
}

// The engine's own vertex structs are two flag sets; their bytes and the
// flags' stride must agree, and the compiler checks it.
static_assert(assetlib::vertexStride(Vertex::kVertexFlags) == sizeof(Vertex),
              "Vertex and its flags disagree");
static_assert(assetlib::vertexStride(SkinnedVertex::kVertexFlags) == sizeof(SkinnedVertex),
              "SkinnedVertex and its flags disagree");

} // namespace

const bgfx::VertexLayout& bgfxLayoutFor(VertexFlags flags) { return layoutForFlags(flags); }

namespace {

// ── Staging ─────────────────────────────────────────────────────────────────
// bgfx::copy is thread-safe (its pool allocator wraps malloc), which is the
// property the async loader is built on: the 64 MB memcpy of a texture happens
// on the worker and the main thread only creates a handle.
//
// The null-when-headless guard is not a formality. bgfx::copy dereferences an
// allocator that only exists after bgfx::init, so calling it in a process with
// no device is a crash, not an error — and "parse a mesh in a test" is a thing
// this engine legitimately does.
Blob* copy(const void* data, uint32_t bytes) { return blob(bgfx::copy(data, bytes)); }
Blob* alloc(uint32_t bytes)                   { return blob(bgfx::alloc(bytes)); }
// bgfx calls `release` when it frees the reference, after the create took it.
Blob* adopt(void* data, uint32_t bytes, ReleaseFn release, void* user) {
    return blob(bgfx::makeRef(data, bytes, release, user));
}
void* blobData(Blob* b) { return const_cast<uint8_t*>(mem(b)->data); }
uint32_t blobSize(const Blob* b) { return mem(const_cast<Blob*>(b))->size; }

// ── Creation ────────────────────────────────────────────────────────────────
VertexBufferHandle createVertexBuffer(Blob* data, VertexFlags flags) {
    // The flags were checked where the bytes were read (assetlib::loadMesh
    // refuses a stride they do not describe); refusing here would strand the
    // blob (see Blob in gpu.h).
    const bgfx::VertexBufferHandle h = bgfx::createVertexBuffer(mem(data), layoutForFlags(flags));
    return { bgfx::isValid(h) ? h.idx : kInvalidIdx };
}

IndexBufferHandle createIndexBuffer(Blob* data, IndexFormat fmt) {
    const bgfx::IndexBufferHandle h = (fmt == IndexFormat::U32)
        ? bgfx::createIndexBuffer(mem(data), BGFX_BUFFER_INDEX32)
        : bgfx::createIndexBuffer(mem(data));
    return { bgfx::isValid(h) ? h.idx : kInvalidIdx };
}

// Reported-once bookkeeping. A mis-targeted build fails on EVERY texture for
// the same reason, and printing per texture buries the one line that explains
// it under a thousand identical ones.
bool reportOnce(uint32_t format) {
    static std::mutex          mu;
    static std::set<uint32_t>  seen;
    std::lock_guard<std::mutex> lk(mu);
    return seen.insert(format).second;
}

bool formatSupported(uint32_t format, ColourSpace cs) {

    const bgfx::TextureFormat::Enum fmt = cookedTexBgfxFormat(format);

    // Two refusals that used to be one silent fallback. Defaulting an unknown id
    // to RGBA8 hands block-compressed bytes to the driver as raw pixels: garbage
    // on a good day, a read past the end of a too-small buffer on a bad one.
    if (fmt == bgfx::TextureFormat::Count) {
        if (reportOnce(format))
            std::printf("[gpu] unknown texture format id %u — refusing upload. "
                        "Cooked by a newer engine?\n", format);
        return false;
    }
    // isTextureValid reads caps fixed at device creation, so this is safe to ask
    // from a loader worker — which is the whole point: the answer decides
    // whether the 64 MB decode-and-memcpy is worth doing at all.
    //
    // The sRGB flag goes into the SAME query, because bgfx validates it against
    // the per-format BGFX_CAPS_FORMAT_TEXTURE_2D_SRGB bit: a format can be
    // sampleable and still have no sRGB variant (BC5 never does — it only ever
    // carries normal maps, which is why the cooker never tags one sRGB).
    const uint64_t flags = (cs == ColourSpace::Srgb) ? BGFX_TEXTURE_SRGB : 0;
    if (!bgfx::isTextureValid(0, false, 1, fmt, flags)) {
        // Keyed with the colour space folded in, so "no sRGB BC7" and "no BC7 at
        // all" are reported separately rather than one hiding the other.
        const uint32_t key = format | (cs == ColourSpace::Srgb ? 0x80000000u : 0u);
        if (reportOnce(key))
            std::printf("[gpu] %s%s is not supported by this GPU — %s\n",
                        assetlib::texFormatName(format),
                        cs == ColourSpace::Srgb ? " (sRGB)" : "",
                        cs == ColourSpace::Srgb
                            ? "no sRGB variant of this format on this backend."
                            : "this content was cooked for a different target. "
                              "Re-cook with COOK_TEX_TARGET=bc|astc|etc2.");
        return false;
    }
    return true;
}

TextureHandle createTexture2D(uint16_t width, uint16_t height, uint16_t mips,
                              uint32_t format, ColourSpace cs, Blob* data) {
    // BACKSTOP, not the check. Callers pre-check with textureFormatSupported()
    // before staging, because refusing here strands `data` for the life of the
    // process — the backend has no way to release staging memory no command
    // consumed. Reaching this branch with a live blob is a caller bug, and it
    // says so rather than failing quietly.
    if (!formatSupported(format, cs)) {
        std::printf("[gpu] BUG: createTexture2D refused format %u (%ux%u) with a "
                    "staged payload — %u bytes are now stranded for the life of "
                    "the process. Call textureFormatSupported() BEFORE staging "
                    "(render/gpu.h).\n", format, width, height, mem(data)->size);
        return {};
    }

    const bgfx::TextureHandle h = bgfx::createTexture2D(
        width, height, mips > 1, 1, cookedTexBgfxFormat(format),
        cs == ColourSpace::Srgb ? BGFX_TEXTURE_SRGB : 0, mem(data));
    return { bgfx::isValid(h) ? h.idx : kInvalidIdx };
}

// ── Destruction ─────────────────────────────────────────────────────────────
void destroyVertexBuffer(uint16_t idx) { bgfx::destroy(bgfx::VertexBufferHandle{idx}); }
void destroyIndexBuffer(uint16_t idx)  { bgfx::destroy(bgfx::IndexBufferHandle{idx}); }
void destroyTexture(uint16_t idx)      { bgfx::destroy(bgfx::TextureHandle{idx}); }
void destroyFrameBuffer(uint16_t idx)  { bgfx::destroy(bgfx::FrameBufferHandle{idx}); }

const Backend kBgfx = {
    "bgfx",
    copy, alloc, adopt, blobData, blobSize,
    createVertexBuffer, createIndexBuffer,
    formatSupported, createTexture2D,
    destroyVertexBuffer, destroyIndexBuffer, destroyTexture, destroyFrameBuffer,
};

} // namespace

const Backend& bgfxBackend() { return kBgfx; }

} // namespace gpu
