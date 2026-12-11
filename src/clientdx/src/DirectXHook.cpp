#include "DirectXHook.h"
#include "MemoryUtils.h"
#include "logger.h"

#include <cstring>

static DirectXHook* hookInstance = nullptr;

HRESULT __stdcall OnPresent(IDXGISwapChain* pThis, UINT syncInterval, UINT flags)
{
    if (hookInstance && hookInstance->renderer) {
        hookInstance->renderer->OnPresent(pThis, syncInterval, flags);
    }
    return ((Present)hookInstance->presentReturnAddress)(pThis, syncInterval, flags);
}

HRESULT __stdcall OnResizeBuffers(
    IDXGISwapChain* pThis,
    UINT bufferCount,
    UINT width,
    UINT height,
    DXGI_FORMAT newFormat,
    UINT swapChainFlags)
{
    if (hookInstance && hookInstance->renderer) {
        hookInstance->renderer->OnResizeBuffers(pThis, bufferCount, width, height, newFormat, swapChainFlags);
    }
    return ((ResizeBuffers)hookInstance->resizeBuffersReturnAddress)(
        pThis, bufferCount, width, height, newFormat, swapChainFlags);
}

DirectXHook::DirectXHook(ID3DRenderer* renderer) : renderer(renderer)
{
    hookInstance = this;
}

void DirectXHook::Hook()
{
    igt::LogInfo("DirectXHook: creating dummy DX11 swapchain...");
    IDXGISwapChain* dummySwapChain = CreateDummySwapChain();
    if (!dummySwapChain) {
        igt::LogError("DirectXHook: failed to create dummy DX11 swapchain");
        return;
    }

    HookSwapChain(
        dummySwapChain,
        (uintptr_t)&OnPresent,
        (uintptr_t)&OnResizeBuffers,
        &presentReturnAddress,
        &resizeBuffersReturnAddress);

    dummySwapChain->Release();
    igt::LogInfo("DirectXHook: DX11 Present and ResizeBuffers hooked");
}

IDXGISwapChain* DirectXHook::CreateDummySwapChain()
{
    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(WNDCLASSEXW);
    wc.style = CS_HREDRAW | CS_VREDRAW;
    wc.lpfnWndProc = DefWindowProcW;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.lpszClassName = L"IGTDummyDX11Window";
    RegisterClassExW(&wc);

    HWND hWnd = CreateWindowW(
        wc.lpszClassName,
        L"",
        WS_OVERLAPPEDWINDOW,
        0, 0, 100, 100,
        nullptr, nullptr, wc.hInstance, nullptr);

    DXGI_SWAP_CHAIN_DESC sd{};
    sd.BufferCount = 1;
    sd.BufferDesc.Width = 100;
    sd.BufferDesc.Height = 100;
    sd.BufferDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    sd.BufferDesc.RefreshRate.Numerator = 60;
    sd.BufferDesc.RefreshRate.Denominator = 1;
    sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    sd.OutputWindow = hWnd;
    sd.SampleDesc.Count = 1;
    sd.SampleDesc.Quality = 0;
    sd.Windowed = TRUE;
    sd.SwapEffect = DXGI_SWAP_EFFECT_DISCARD;

    D3D_FEATURE_LEVEL featureLevels[] = {
        D3D_FEATURE_LEVEL_11_0,
        D3D_FEATURE_LEVEL_10_1,
        D3D_FEATURE_LEVEL_10_0,
    };
    D3D_FEATURE_LEVEL obtainedLevel = D3D_FEATURE_LEVEL_11_0;
    ID3D11Device* device = nullptr;
    ID3D11DeviceContext* context = nullptr;
    IDXGISwapChain* swapChain = nullptr;

    HRESULT hr = D3D11CreateDeviceAndSwapChain(
        nullptr,
        D3D_DRIVER_TYPE_HARDWARE,
        nullptr,
        0,
        featureLevels,
        3,
        D3D11_SDK_VERSION,
        &sd,
        &swapChain,
        &device,
        &obtainedLevel,
        &context);

    if (FAILED(hr)) {
        hr = D3D11CreateDeviceAndSwapChain(
            nullptr,
            D3D_DRIVER_TYPE_WARP,
            nullptr,
            0,
            featureLevels,
            3,
            D3D11_SDK_VERSION,
            &sd,
            &swapChain,
            &device,
            &obtainedLevel,
            &context);
    }

    if (context) context->Release();
    if (device) device->Release();
    if (hWnd) DestroyWindow(hWnd);
    UnregisterClassW(wc.lpszClassName, wc.hInstance);

    if (FAILED(hr)) {
        return nullptr;
    }
    return swapChain;
}

void DirectXHook::HookSwapChain(
    IDXGISwapChain* dummySwapChain,
    uintptr_t presentDetourFunction,
    uintptr_t resizeBuffersDetourFunction,
    uintptr_t* presentReturnAddr,
    uintptr_t* resizeBuffersReturnAddr)
{
    void** vtable = *(void***)dummySwapChain;
    uintptr_t presentAddr = (uintptr_t)vtable[8];
    uintptr_t resizeBuffersAddr = (uintptr_t)vtable[13];

    *presentReturnAddr = MemoryUtils::Hook((void*)presentAddr, (void*)presentDetourFunction);
    *resizeBuffersReturnAddr = MemoryUtils::Hook((void*)resizeBuffersAddr, (void*)resizeBuffersDetourFunction);
}
