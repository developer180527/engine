// d3d12_messages — the D3D12 debug layer's errors on stderr as they happen
// (ENGINE_GPU_DEBUG, WO-157).
//
// bgfx keeps the layer's messages in the device's info queue and prints them
// at the end of a frame. A refused call ends the frame first: bgfx's fatal
// "CreateGraphicsPipelineState FAILED 0x80070057" fires inside the call, and
// the message that says why stays in the queue, unread. Windows' own route
// (OutputDebugString) did not carry it either. ID3D12InfoQueue1's callback
// runs inside the refused call, before bgfx sees its result.
//
// IGNORE_FILTERS: bgfx's storage filter denies the whole STATE_CREATION
// category, which is where CreateGraphicsPipelineState says why it refused,
// and a callback sees only what the filter lets through otherwise (CI run
// 48980317047: registered, and silent).
//
// Errors and corruption only: the warnings bgfx provokes on every start (a
// fence wait at zero, an initial state D3D12 ignores) would bury them.
//
// Its own TU: <windows.h>'s macros (ERROR, min, max) stay out of the renderer.
// The interface needs a Windows 11 runtime; on an older one this says so and
// returns, and bgfx's end-of-frame dump is all there is.
#include "render/renderer/d3d12_messages.h"

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <d3d12.h>
#include <d3d12sdklayers.h>
#include <cstdio>

namespace render {

namespace {
void CALLBACK say(D3D12_MESSAGE_CATEGORY, D3D12_MESSAGE_SEVERITY severity, D3D12_MESSAGE_ID id,
                  LPCSTR description, void*) {
    if (severity > D3D12_MESSAGE_SEVERITY_ERROR) return;
    std::fprintf(stderr, "D3D12 %s #%d: %s\n",
                 severity == D3D12_MESSAGE_SEVERITY_CORRUPTION ? "CORRUPTION" : "ERROR",
                 int(id), description ? description : "");
    std::fflush(stderr);
}
} // namespace

void reportD3D12Messages(void* device) {
    if (!device) return;
    ID3D12InfoQueue1* queue = nullptr;
    if (FAILED(static_cast<IUnknown*>(device)->QueryInterface(__uuidof(ID3D12InfoQueue1),
                                                              reinterpret_cast<void**>(&queue)))) {
        std::fprintf(stderr, "D3D12: no ID3D12InfoQueue1 (debug layer off, or before Windows 11): "
                             "its errors show only at a frame's end\n");
        return;
    }
    DWORD cookie = 0;
    if (FAILED(queue->RegisterMessageCallback(say, D3D12_MESSAGE_CALLBACK_IGNORE_FILTERS, nullptr, &cookie)))
        std::fprintf(stderr, "D3D12: the debug layer refused a message callback\n");
    queue->Release();   // the device keeps the queue, and the callback with it
}

} // namespace render

#else

namespace render {
void reportD3D12Messages(void*) {}
} // namespace render

#endif
