#pragma once

#include <windows.h>
#include <d3d12.h>
#include <dxgi1_4.h>
#include "d3d_renderer.h"

class DirectX12Hook
{
public:
    DirectX12Hook(ID3DRenderer* renderer);
    bool Hook();

private:
    static inline ID3DRenderer* renderer_ = nullptr;
    static inline uintptr_t presentReturnAddr_ = 0;
    static inline uintptr_t resizeBuffersReturnAddr_ = 0;
    static inline uintptr_t executeCommandListsReturnAddr_ = 0;

    static HRESULT WINAPI PresentDetour(IDXGISwapChain* pThis, UINT syncInterval, UINT flags);
    static HRESULT WINAPI ResizeBuffersDetour(IDXGISwapChain* pThis, UINT bufferCount, UINT width, UINT height, DXGI_FORMAT newFormat, UINT swapChainFlags);
    static void WINAPI ExecuteCommandListsDetour(ID3D12CommandQueue* pThis, UINT numCommandLists, ID3D12CommandList* const* ppCommandLists);
};
