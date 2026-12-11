#pragma once

#include <d3d11.h>
#include <windows.h>
#include <cstdint>

#include "d3d_renderer.h"

typedef HRESULT(__stdcall* Present)(IDXGISwapChain* This, UINT SyncInterval, UINT Flags);
typedef HRESULT(__stdcall* ResizeBuffers)(IDXGISwapChain* This, UINT BufferCount, UINT Width, UINT Height, DXGI_FORMAT NewFormat, UINT SwapChainFlags);

// Hooks DirectX 11 IDXGISwapChain::Present and ResizeBuffers.
class DirectXHook
{
public:
    ID3DRenderer* renderer = nullptr;
    uintptr_t presentReturnAddress = 0;
    uintptr_t resizeBuffersReturnAddress = 0;

    explicit DirectXHook(ID3DRenderer* renderer);
    void Hook();

private:
    IDXGISwapChain* CreateDummySwapChain();
    void HookSwapChain(
        IDXGISwapChain* dummySwapChain,
        uintptr_t presentDetourFunction,
        uintptr_t resizeBuffersDetourFunction,
        uintptr_t* presentReturnAddress,
        uintptr_t* resizeBuffersReturnAddress);
};
