#include "hook.h"
#include "renderer.h"
#include "memory_utils.h"
#include "logger.h"

DirectX10Hook::DirectX10Hook(DX10Renderer* renderer)
{
    renderer_ = renderer;
}

HRESULT WINAPI DirectX10Hook::PresentDetour(IDXGISwapChain* pThis, UINT syncInterval, UINT flags)
{
    if (renderer_)
    {
        renderer_->OnPresent(pThis, syncInterval, flags);
    }
    using PresentFn = HRESULT(WINAPI*)(IDXGISwapChain*, UINT, UINT);
    return reinterpret_cast<PresentFn>(presentReturnAddr_)(pThis, syncInterval, flags);
}

HRESULT WINAPI DirectX10Hook::ResizeBuffersDetour(IDXGISwapChain* pThis, UINT bufferCount, UINT width, UINT height, DXGI_FORMAT newFormat, UINT swapChainFlags)
{
    if (renderer_)
    {
        renderer_->OnResizeBuffers(pThis, bufferCount, width, height, newFormat, swapChainFlags);
    }
    using ResizeBuffersFn = HRESULT(WINAPI*)(IDXGISwapChain*, UINT, UINT, UINT, DXGI_FORMAT, UINT);
    return reinterpret_cast<ResizeBuffersFn>(resizeBuffersReturnAddr_)(pThis, bufferCount, width, height, newFormat, swapChainFlags);
}

bool DirectX10Hook::Hook()
{
    IGT_LOG_INFO("DirectX10Hook: initializing dummy DX10 device & swapchain");

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.style = CS_CLASSDC;
    wc.lpfnWndProc = DefWindowProcW;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.lpszClassName = L"IGT_DX10_DummyWindow";
    RegisterClassExW(&wc);

    HWND hwnd = CreateWindowW(wc.lpszClassName, L"IGT_DX10_Dummy", WS_OVERLAPPEDWINDOW,
                              0, 0, 100, 100, nullptr, nullptr, wc.hInstance, nullptr);

    DXGI_SWAP_CHAIN_DESC sd{};
    sd.BufferCount = 1;
    sd.BufferDesc.Width = 100;
    sd.BufferDesc.Height = 100;
    sd.BufferDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    sd.OutputWindow = hwnd;
    sd.SampleDesc.Count = 1;
    sd.Windowed = TRUE;
    sd.SwapEffect = DXGI_SWAP_EFFECT_DISCARD;

    IDXGISwapChain* swapChain = nullptr;
    ID3D10Device* device = nullptr;

    wchar_t sysDir[MAX_PATH] = {};
    GetSystemDirectoryW(sysDir, MAX_PATH);
    std::wstring sysD3d10 = std::wstring(sysDir) + L"\\d3d10.dll";
    HMODULE hSysD3d10 = LoadLibraryW(sysD3d10.c_str());
    using PFN_D3D10CreateDeviceAndSwapChain = HRESULT(WINAPI*)(
        IDXGIAdapter*, D3D10_DRIVER_TYPE, HMODULE, UINT, UINT,
        DXGI_SWAP_CHAIN_DESC*, IDXGISwapChain**, ID3D10Device**);
    auto fnCreate = hSysD3d10
        ? reinterpret_cast<PFN_D3D10CreateDeviceAndSwapChain>(
              GetProcAddress(hSysD3d10, "D3D10CreateDeviceAndSwapChain"))
        : nullptr;

    HRESULT hr = fnCreate
        ? fnCreate(nullptr, D3D10_DRIVER_TYPE_HARDWARE, nullptr, 0,
                   D3D10_SDK_VERSION, &sd, &swapChain, &device)
        : E_FAIL;

    if (FAILED(hr) && fnCreate)
    {
        IGT_LOG_WARN("DirectX10Hook: HARDWARE failed (0x%08X), trying WARP", static_cast<unsigned>(hr));
        hr = fnCreate(nullptr, D3D10_DRIVER_TYPE_WARP, nullptr, 0,
                      D3D10_SDK_VERSION, &sd, &swapChain, &device);
    }

    if (FAILED(hr) || !swapChain)
    {
        IGT_LOG_ERROR("DirectX10Hook: D3D10CreateDeviceAndSwapChain failed (0x%08X)", static_cast<unsigned>(hr));
        if (swapChain) swapChain->Release();
        if (device) device->Release();
        if (hwnd) DestroyWindow(hwnd);
        UnregisterClassW(wc.lpszClassName, wc.hInstance);
        return false;
    }

    void** vtable = *reinterpret_cast<void***>(swapChain);
    uintptr_t presentAddr = reinterpret_cast<uintptr_t>(vtable[8]);
    uintptr_t resizeBuffersAddr = reinterpret_cast<uintptr_t>(vtable[13]);

    MemoryUtils::PlaceHook(presentAddr, reinterpret_cast<uintptr_t>(PresentDetour), &presentReturnAddr_);
    MemoryUtils::PlaceHook(resizeBuffersAddr, reinterpret_cast<uintptr_t>(ResizeBuffersDetour), &resizeBuffersReturnAddr_);
    IGT_LOG_INFO("DirectX10Hook: PlaceHook Present=%p (ret=%p) ResizeBuffers=%p (ret=%p)",
                 reinterpret_cast<void*>(presentAddr), reinterpret_cast<void*>(presentReturnAddr_),
                 reinterpret_cast<void*>(resizeBuffersAddr), reinterpret_cast<void*>(resizeBuffersReturnAddr_));

    swapChain->Release();
    device->Release();
    DestroyWindow(hwnd);
    UnregisterClassW(wc.lpszClassName, wc.hInstance);

    IGT_LOG_INFO("DirectX10Hook: hooks installed successfully");
    return true;
}
