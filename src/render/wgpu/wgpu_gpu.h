#pragma once
// ── wgpu_gpu — wgpu's backend for the asset path's upload seam (WO-146) ─────
//
// The runtime's loaders upload meshes and textures through render/gpu.h
// without naming a renderer. While the wgpu renderer is up it opens this
// backend on its device, so what they upload is wgpu's: buffers and textures
// in pools here, named by the seam's 16-bit handles. The renderer looks a
// handle up to draw with it.
//
// One device at a time (one renderer runs). close() removes the backend from
// the seam and releases everything still alive; handles given out before are
// dead from then on, as bgfx's are once its device is down.
#include <cstdint>

#include <webgpu.h>

#include "render/gpu.h"

namespace wgpugpu {

struct VertexBuffer {
    WGPUBuffer buffer = nullptr;
    uint32_t flags = 0;          // the cooked vertex format (mesh_asset.h)
    uint64_t bytes = 0;
};
struct IndexBuffer {
    WGPUBuffer buffer = nullptr;
    bool use32 = true;
    uint64_t bytes = 0;
};

// Opens the seam on this device and queue: installs the backend. The texture
// formats it can upload are those whose compression feature the device has.
// False, and nothing changes, while another device has it open: one renderer
// runs at a time, and a second one (a test's) has no seam.
bool open(WGPUDevice device, WGPUQueue queue);
// Removes the backend from the seam and releases every buffer and texture it
// still holds, if this device opened it. Before the device is released.
void close(WGPUDevice device);

// What a handle the seam gave out is, while the backend is open; a null
// buffer or view for an invalid handle, a destroyed one, or one another
// backend made. Copies: a pool may grow under a pointer.
// Empty, too, when `device` is not the one the seam is open on.
VertexBuffer vertexBuffer(WGPUDevice device, gpu::VertexBufferHandle h);
IndexBuffer indexBuffer(WGPUDevice device, gpu::IndexBufferHandle h);
WGPUTextureView textureView(WGPUDevice device, gpu::TextureHandle h);

// A texture the renderer made (a UI panel's target) handed to the seam, which
// owns it from here: gpu::destroy releases it, as any uploaded texture. An
// invalid handle, and nothing taken, when the seam is not open on `device` or
// its pool is full: the caller still owns both then.
gpu::TextureHandle adoptTexture(WGPUDevice device, WGPUTexture texture, WGPUTextureView view);
// Resources alive in the pools, and how many the last close() released: a
// test's leak check (each release is wgpu's, counted where it is made).
// A cooked vertex attribute (one VF_* bit, mesh_asset.h) as wgpu's vertex format.
WGPUVertexFormat vertexFormat(uint32_t attribute);

uint32_t liveResources();
uint32_t releasedAtLastClose();

} // namespace wgpugpu
