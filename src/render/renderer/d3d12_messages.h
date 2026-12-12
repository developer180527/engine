#pragma once
// The D3D12 debug layer's errors printed as they happen (d3d12_messages.cpp).
// `device` is bgfx's ID3D12Device (bgfx::getInternalData()->context); call
// once after bgfx::init with the debug layer on. A no-op off Windows.

namespace render {
void reportD3D12Messages(void* device);
}
