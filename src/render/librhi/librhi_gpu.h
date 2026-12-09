#pragma once
// ── librhi_gpu — librhi's backend for the asset path's upload seam (WO-090) ──
//
// The runtime's loaders upload meshes and textures through render/gpu.h
// without naming a renderer. While the librhi renderer is up it opens this
// backend on its device, so what they upload is librhi's: buffers and
// textures in pools here, named by the seam's 16-bit handles. The renderer
// looks a handle up to draw with it.
//
// librhi is bindless: what a shader needs of a texture or buffer is its index
// in librhi's heap (the handle's `index`), handed over in root constants. It
// has no vertex buffers: a mesh's vertices are a storage buffer the vertex
// shader pulls from by index; its indices are an index buffer.
//
// Uploads go through a staging buffer, copied on the graphics queue and
// submitted at once: librhi's destroys wait for the GPU, so the staging
// buffer is released as soon as the copy is submitted.
//
// One device at a time (one renderer runs). close() removes the backend from
// the seam and releases everything still alive; handles given out before are
// dead from then on, as bgfx's are once its device is down.
#include <cstddef>
#include <cstdint>

#include <rhi/rhi.h>

#include "render/gpu.h"

namespace librhigpu {

struct VertexBuffer {
    RhiBuffer buffer{};
    uint32_t flags = 0;          // the cooked vertex format (mesh_asset.h)
    uint64_t bytes = 0;
};
struct IndexBuffer {
    RhiBuffer buffer{};
    bool use32 = true;
    uint64_t bytes = 0;
};

// Opens the seam on this device: installs the backend. The texture formats it
// can upload are those librhi samples on this device. False, and nothing
// changes, while another device or another renderer's backend has it open:
// one renderer runs at a time, and a second one (a test's) has no seam.
bool open(RhiDevice* device);
// Removes the backend from the seam and destroys every buffer and texture it
// still holds, if this device opened it. Before the device is destroyed.
void close(RhiDevice* device);

// What a handle the seam gave out is, while the backend is open; a zero
// librhi handle for an invalid handle, a destroyed one, one another backend
// made, or a `device` the seam is not open on.
VertexBuffer vertexBuffer(RhiDevice* device, gpu::VertexBufferHandle h);
IndexBuffer indexBuffer(RhiDevice* device, gpu::IndexBufferHandle h);
RhiTexture texture(RhiDevice* device, gpu::TextureHandle h);

// A texture (an assetlib::kTex* format, its mip chain as cooked) uploaded to
// `device` and owned by the caller, outside the seam's pools: the renderer's
// own (its fallbacks), on whichever device it has, seam or not. Zero, with
// the reason printed, when librhi cannot make or fill it.
RhiTexture uploadTexture(RhiDevice* device, uint32_t width, uint32_t height, uint32_t mips, uint32_t format,
                         gpu::ColourSpace cs, const void* bytes, size_t size, const char* name);

// A texture the renderer made (a UI panel's target) handed to the seam, which
// owns it from here: gpu::destroy releases it, as any uploaded texture. An
// invalid handle, and nothing taken, when the seam is not open on `device` or
// its pool is full: the caller still owns it then.
gpu::TextureHandle adoptTexture(RhiDevice* device, RhiTexture texture);

// Resources alive in the pools, uploads that failed, and how many the last
// close() released: a test's leak and error checks.
uint32_t liveResources();
uint32_t failedUploads();
uint32_t releasedAtLastClose();

}  // namespace librhigpu
