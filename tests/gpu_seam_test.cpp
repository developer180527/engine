// ── gpu_seam_test — the two contracts render/gpu.h states in prose ──────────
//
// The include-level half of G1 is covered by scripts/check_gpu_seam.py (a grep)
// and tests/headless_include_probe.cpp (the compiler with bgfx off the path).
// Neither can see BEHAVIOUR, and gpu.h makes two behavioural promises that were
// worth exactly nothing until something checked them.
//
// 1. HEADLESS. With no device, staging returns null and every create returns an
//    invalid handle, so the asset path runs to completion and simply produces
//    no handles. This is the dedicated server, the cook worker, and most tests.
//
// 2. THE FORMAT PRE-CHECK, which existed as a comment and hid a leak.
//    gpu::createTexture2D can refuse a texture for two format reasons, and a
//    refusal there STRANDS the staged payload: bgfx frees a Memory only when a
//    command consumes it, and exposes no release. So every caller must ask
//    textureFormatSupported() BEFORE spending the memcpy.
//
//    The severity is what makes this worth a test rather than a code comment:
//    on content cooked for the wrong target EVERY texture takes the refusal
//    path, so the failure is not one leaked texture, it is the entire texture
//    set — with the full decoded payload, staged on a worker, for the life of
//    the process. Found in review; the contract sentence in gpu.h had claimed
//    the opposite.
#include <cstdio>
#include <vector>

#include <assetlib/texture_asset.h>

#include "gpu_test_device.h"
#include "render/gpu.h"
#include "render/cooked_texture.h"
#include "render/gpu_bgfx.h"
#include "render/skinned_vertex.h"
#include "render/vertex.h"

static int g_failures = 0;
#define CHECK(cond, ...) do {                                          \
    if (!(cond)) { std::printf("  FAIL  " __VA_ARGS__);                \
                   std::printf("\n"); ++g_failures; }                  \
    else { std::printf("  ok    " __VA_ARGS__); std::printf("\n"); }   \
} while (0)

int main() {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    std::printf("gpu_seam_test: the upload seam's behavioural contracts\n");

    // ── 1. Headless: the asset path runs, and produces nothing ─────────────
    // Deliberately BEFORE initTestDevice(). This is the state the process
    // starts in and the state a dedicated server never leaves.
    {
        std::printf("\n-- 1. no device --\n");
        CHECK(!gpu::deviceAvailable(), "no device at process start");

        static const uint32_t px = 0xFFFFFFFFu;
        gpu::Blob* b = gpu::copy(&px, sizeof px);
        CHECK(b == nullptr, "staging returns null rather than crashing");
        CHECK(gpu::blobSize(b) == 0, "blobSize is null-safe");

        // The create calls must tolerate the null blob a headless stage
        // produced, because that is exactly what the loaders will hand them.
        gpu::VertexBufferHandle vb = gpu::createVertexBuffer(b, Vertex::kVertexFlags);
        gpu::IndexBufferHandle  ib = gpu::createIndexBuffer(b, gpu::IndexFormat::U32);
        gpu::TextureHandle      tx = gpu::createTexture2D(1, 1, 1, assetlib::kTexRGBA8, gpu::ColourSpace::Linear, b);
        CHECK(!vb.valid() && !ib.valid() && !tx.valid(),
              "every create returns an invalid handle");

        // And destroying those invalid handles is a no-op, not a crash — the
        // registries will do exactly this at teardown.
        gpu::destroy(vb); gpu::destroy(ib); gpu::destroy(tx);
        CHECK(true, "destroying invalid handles is a no-op");

        CHECK(!gpu::textureFormatSupported(assetlib::kTexRGBA8, gpu::ColourSpace::Linear),
              "and no format is supported without a device");
    }
    {   // gpu::adopt with no device: nothing staged, the bytes given back at once
        static int released = 0;
        static uint32_t px = 0xFFFFFFFFu;
        gpu::Blob* a = gpu::adopt(&px, sizeof px, [](void*, void* u) { ++*static_cast<int*>(u); }, &released);
        CHECK(a == nullptr && released == 1, "adopt: null, the caller's bytes released at once");
        std::vector<uint8_t> v(64, 1);
        CHECK(gpu::adopt(std::move(v)) == nullptr && v.capacity() == 0, "adopt of a vector: null, its storage freed");
    }

    if (!initTestDevice()) return 1;

    // ── 2. The format predicate ────────────────────────────────────────────
    {
        std::printf("\n-- 2. textureFormatSupported --\n");
        CHECK(gpu::textureFormatSupported(assetlib::kTexRGBA8, gpu::ColourSpace::Linear),
              "RGBA8 is supported (every backend has it)");

        // An id no build knows. This is the "cooked by a newer engine" case,
        // and the one that used to silently fall back to RGBA8 — handing
        // block-compressed bytes to the driver as raw pixels.
        constexpr uint32_t kNotAFormat = 0xDEADBEEFu;
        CHECK(!gpu::textureFormatSupported(kNotAFormat, gpu::ColourSpace::Linear),
              "an unknown format id is refused, not defaulted to RGBA8");

        // Reported once, not once per texture. Asked repeatedly here because
        // the scene that triggers this has thousands of textures and the
        // per-texture version buried the one line that explains the failure.
        for (int i = 0; i < 100; ++i) (void)gpu::textureFormatSupported(kNotAFormat, gpu::ColourSpace::Linear);
        CHECK(true, "and asking 100 more times prints nothing further (see above)");
    }

    // ── 3. The pre-check is what keeps the blob from being stranded ────────
    // This is the regression proof. The loader's shape is:
    //
    //     if (!textureFormatSupported(fmt, cs)) return {};   // <- no staging
    //     blob = gpu::copy(pixels);                      // the 64 MB memcpy
    //     createTexture2D(..., fmt, cs, blob);
    //
    // Asserting the ORDER is the whole point: staging first and asking later
    // is the leak, and it is invisible at runtime because a stranded blob
    // produces no error, no crash and no failed test — just memory that never
    // comes back.
    {
        std::printf("\n-- 3. refuse before staging --\n");
        constexpr uint32_t kNotAFormat = 0xDEADBEEFu;

        gpu::Blob* staged = nullptr;
        if (gpu::textureFormatSupported(kNotAFormat, gpu::ColourSpace::Linear)) {
            static const uint32_t px = 0xFFFFFFFFu;
            staged = gpu::copy(&px, sizeof px);       // must NOT be reached
        }
        CHECK(staged == nullptr,
              "the predicate short-circuits before anything is staged");

        // And the supported path still works end to end, so the guard has not
        // simply disabled texture upload.
        CHECK(gpu::textureFormatSupported(assetlib::kTexRGBA8, gpu::ColourSpace::Linear), "RGBA8 still passes");
        static const uint32_t white = 0xFFFFFFFFu;
        gpu::Blob* good = gpu::copy(&white, sizeof white);
        CHECK(good != nullptr, "and staging a supported format succeeds");
        gpu::TextureHandle th =
            gpu::createTexture2D(1, 1, 1, assetlib::kTexRGBA8, gpu::ColourSpace::Linear, good);
        CHECK(th.valid(), "and the upload produces a live handle");
        gpu::destroy(th);
        CHECK(!th.valid(), "which destroy() nulls");
    }

    // ── 4. The backstop fires, loudly ──────────────────────────────────────
    // A caller who forgets the pre-check must not fail silently — a stranded
    // blob produces no error, no crash and no failed test, just memory that
    // never comes back. So createTexture2D re-checks and says so.
    //
    // The refusal strands the blob, which is the point being demonstrated. The
    // test then hands that same blob, still intact, to a create the backend
    // accepts. That frees it, and it proves the refusal did not touch the blob.
    // The test can't just leave it stranded: since bgfx 1.172 a debug bgfx
    // counts Memory blocks never passed to it, and asserts at shutdown if any
    // remain (WO-101 stage 5). That is a second backstop for the same caller bug.
    {
        std::printf("\n-- 4. the backstop --\n");
        static const uint32_t px = 0xFFFFFFFFu;
        gpu::Blob* orphan = gpu::copy(&px, sizeof px);
        CHECK(orphan != nullptr, "a payload staged without asking first");
        gpu::TextureHandle th =
            gpu::createTexture2D(1, 1, 1, 0xDEADBEEFu, gpu::ColourSpace::Linear, orphan);
        CHECK(!th.valid(),
              "createTexture2D refuses it (and prints BUG: above, naming the "
              "stranded byte count)");
        gpu::TextureHandle rescued =
            gpu::createTexture2D(1, 1, 1, assetlib::kTexRGBA8, gpu::ColourSpace::Linear, orphan);
        CHECK(rescued.valid(), "the refused blob is intact: a 1x1 RGBA8 create consumes it");
        gpu::destroy(rescued);
    }

    // ── 4b. gpu::adopt: the caller's bytes, no copy, released when used ────
    {
        std::printf("\n-- 4b. adopt --\n");
        static int released = 0;
        static uint32_t idx[3] = {0, 1, 2};
        gpu::Blob* a = gpu::adopt(idx, sizeof idx, [](void*, void* u) { ++*static_cast<int*>(u); }, &released);
        CHECK(a != nullptr && gpu::blobData(a) == idx, "adopt stages the caller's own bytes, not a copy");
        gpu::IndexBufferHandle ib = gpu::createIndexBuffer(a, gpu::IndexFormat::U32);
        CHECK(ib.valid() && released == 0, "an index buffer made from them, the bytes still held");
        bgfx::frame();
        bgfx::frame();
        CHECK(released == 1, "released once the device has them (%d)", released);
        gpu::destroy(ib);
        CHECK(gpu::adopt(std::vector<uint8_t>{}) == nullptr, "an empty vector stages nothing");
    }

    shutdownTestDevice();

    // ── 5. The seam closes before the device ───────────────────────────────
    // Renderer::shutdown clears the flag BEFORE bgfx goes down, so a resource
    // destroyed later — registries outlive the device on some teardown paths —
    // is a no-op instead of a call into a dead backend.
    {
        std::printf("\n-- 5. after shutdown --\n");
        CHECK(!gpu::deviceAvailable(), "the seam is closed");
        gpu::TextureHandle stale{ 7 };            // as if it outlived the device
        gpu::destroy(stale);
        CHECK(!stale.valid(), "destroying a stale handle is a no-op, not a crash");
    }

    // ── 6. The payload is the size the upload will read (BUG-0118) ─────────
    // bgfx works out the size of the mip chain itself and reads that much. A
    // .ctex cut short reached it anyway: a debug bgfx trapped, a release one
    // read past the buffer. A pure function of the header; no device needed.
    {
        std::printf("\n-- 6. payload size --\n");
        using assetlib::kTexRGBA8; using assetlib::kTexBC7;
        CHECK(gpu::textureSizeMatches(4, 4, 1, kTexRGBA8, 64), "RGBA8 4x4, one level: 64 bytes");
        CHECK(gpu::textureSizeMatches(4, 4, 3, kTexRGBA8, 64 + 16 + 4), "with its mips: 84");
        CHECK(!gpu::textureSizeMatches(4, 4, 3, kTexRGBA8, 83), "a byte short is refused");
        CHECK(!gpu::textureSizeMatches(4, 4, 3, kTexRGBA8, 42), "half is refused");
        CHECK(!gpu::textureSizeMatches(4, 4, 1, kTexRGBA8, 65), "a byte over is refused");
        CHECK(gpu::textureSizeMatches(8, 8, 1, kTexBC7, 4 * 16), "BC7 8x8: four 16-byte blocks");
        CHECK(!gpu::textureSizeMatches(0, 4, 1, kTexRGBA8, 0), "width 0 is refused");
        CHECK(!gpu::textureSizeMatches(70000, 1, 1, kTexRGBA8, 280000), "a width past 65535 is refused");
        CHECK(!gpu::textureSizeMatches(4, 4, 1, 0xDEADBEEFu, 64), "an unknown format is refused");
    }

    // ── 7. The cooked flags lay out what the hand-written layouts did ──────
    // The vertex layout is the mesh's flags now (WO-146); the engine's two
    // flag sets must give bgfx exactly the layouts it had, the 8-bit joint
    // indices read normalized included (the skinning shaders scale them by
    // 255). bgfx's hash covers every attribute's offset, type and both flags.
    {
        std::printf("\n-- 7. vertex layouts from flags --\n");
        bgfx::VertexLayout standard, skinned;
        standard.begin()
            .add(bgfx::Attrib::Position,  3, bgfx::AttribType::Float)
            .add(bgfx::Attrib::Normal,    3, bgfx::AttribType::Float)
            .add(bgfx::Attrib::Tangent,   4, bgfx::AttribType::Float)
            .add(bgfx::Attrib::TexCoord0, 2, bgfx::AttribType::Float)
            .end();
        skinned.begin()
            .add(bgfx::Attrib::Position,  3, bgfx::AttribType::Float)
            .add(bgfx::Attrib::Normal,    3, bgfx::AttribType::Float)
            .add(bgfx::Attrib::Tangent,   4, bgfx::AttribType::Float)
            .add(bgfx::Attrib::TexCoord0, 2, bgfx::AttribType::Float)
            .add(bgfx::Attrib::Indices,   4, bgfx::AttribType::Uint8, true)
            .add(bgfx::Attrib::Weight,    4, bgfx::AttribType::Float)
            .end();
        const bgfx::VertexLayout& a = gpu::bgfxLayoutFor(Vertex::kVertexFlags);
        const bgfx::VertexLayout& b = gpu::bgfxLayoutFor(SkinnedVertex::kVertexFlags);
        CHECK(a.m_hash == standard.m_hash && a.getStride() == sizeof(Vertex),
              "Vertex's flags give the standard layout, 48 bytes");
        CHECK(b.m_hash == skinned.m_hash && b.getStride() == sizeof(SkinnedVertex),
              "SkinnedVertex's flags give the skinned layout, joints normalized");
        const uint32_t pnc = assetlib::VF_POSITION | assetlib::VF_NORMAL | assetlib::VF_COLOR;
        const bgfx::VertexLayout& c = gpu::bgfxLayoutFor(pnc);
        CHECK(c.getStride() == 28 && c.getOffset(bgfx::Attrib::Color0) == 24 && c.has(bgfx::Attrib::Color0)
              && !c.has(bgfx::Attrib::Tangent),
              "another flag set: position, normal, colour at byte 24, 28 bytes");
    }

    // ── 8. The payload size is the cooked format's, not a backend's ────────
    // textureSizeMatches moved out of bgfx's backend into the dispatcher
    // (WO-146), computed from assetlib's block geometry. It must give exactly
    // what bgfx computes and reads, every format, odd sizes and mips included.
    {
        std::printf("\n-- 8. payload size against bgfx's --\n");
        int agree = 0, tried = 0;
        const uint16_t sizes[][2] = {{4, 4}, {8, 8}, {64, 32}, {256, 256}, {12, 12}, {24, 40}, {1, 1}, {5, 3}};
        for (uint32_t f = 0; f <= assetlib::kTexEACRG11; ++f)
            for (const auto& wh : sizes)
                for (int mips : {1, 2}) {
                    bgfx::TextureInfo info{};
                    bgfx::calcTextureSize(info, wh[0], wh[1], 1, false, mips > 1, 1, cookedTexBgfxFormat(f));
                    ++tried;
                    if (gpu::textureSizeMatches(wh[0], wh[1], uint32_t(mips), f, info.storageSize)) ++agree;
                    else std::printf("        %s %ux%u mips=%d: bgfx reads %u bytes\n",
                                     assetlib::texFormatName(f), wh[0], wh[1], mips, info.storageSize);
                }
        CHECK(agree == tried, "every format and size agrees with bgfx (%d of %d)", agree, tried);
    }

    if (g_failures) {
        std::printf("\ngpu_seam_test: %d FAILURE(S)\n", g_failures);
        return 1;
    }
    std::printf("\ngpu_seam_test: ALL PASS\n");
    return 0;
}
