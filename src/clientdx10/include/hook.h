#pragma once

#include <windows.h>
#include <d3d10.h>
#include <dxgi.h>

class DX10Renderer;

class DirectX10Hook
{
public:
    explicit DirectX10Hook(DX10Renderer* renderer);
    bool Hook();

private:
    static inline DX10Renderer* renderer_ = nullptr;
    static inline uintptr_t presentReturnAddr_ = 0;
    static inline uintptr_t resizeBuffersReturnAddr_ = 0;

    static HRESULT WINAPI PresentDetour(IDXGISwapChain* pThis, UINT syncInterval, UINT flags);
    static HRESULT WINAPI ResizeBuffersDetour(IDXGISwapChain* pThis, UINT bufferCount, UINT width, UINT height, DXGI_FORMAT newFormat, UINT swapChainFlags);
};
