#include "hook.h"
#include "memory_utils.h"
#include "logger.h"

DirectX12Hook::DirectX12Hook(ID3DRenderer* renderer)
{
    renderer_ = renderer;
}

HRESULT WINAPI DirectX12Hook::PresentDetour(IDXGISwapChain* pThis, UINT syncInterval, UINT flags)
{
    if (renderer_)
    {
        renderer_->OnPresent(pThis, syncInterval, flags);
    }
    using PresentFn = HRESULT(WINAPI*)(IDXGISwapChain*, UINT, UINT);
    return reinterpret_cast<PresentFn>(presentReturnAddr_)(pThis, syncInterval, flags);
}

HRESULT WINAPI DirectX12Hook::ResizeBuffersDetour(IDXGISwapChain* pThis, UINT bufferCount, UINT width, UINT height, DXGI_FORMAT newFormat, UINT swapChainFlags)
{
    if (renderer_)
    {
        renderer_->OnResizeBuffers(pThis, bufferCount, width, height, newFormat, swapChainFlags);
    }
    using ResizeBuffersFn = HRESULT(WINAPI*)(IDXGISwapChain*, UINT, UINT, UINT, DXGI_FORMAT, UINT);
    return reinterpret_cast<ResizeBuffersFn>(resizeBuffersReturnAddr_)(pThis, bufferCount, width, height, newFormat, swapChainFlags);
}

void WINAPI DirectX12Hook::ExecuteCommandListsDetour(ID3D12CommandQueue* pThis, UINT numCommandLists, ID3D12CommandList* const* ppCommandLists)
{
    if (renderer_ && pThis)
    {
        D3D12_COMMAND_QUEUE_DESC desc = pThis->GetDesc();
        if (desc.Type == D3D12_COMMAND_LIST_TYPE_DIRECT)
        {
            renderer_->SetCommandQueue(pThis);
        }
    }
    using ExecuteCommandListsFn = void(WINAPI*)(ID3D12CommandQueue*, UINT, ID3D12CommandList* const*);
    reinterpret_cast<ExecuteCommandListsFn>(executeCommandListsReturnAddr_)(pThis, numCommandLists, ppCommandLists);
}

bool DirectX12Hook::Hook()
{
    IGT_LOG_INFO("DirectX12Hook: initializing dummy DX12 device & swapchain");

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.style = CS_CLASSDC;
    wc.lpfnWndProc = DefWindowProcW;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.lpszClassName = L"IGT_DX12_DummyWindow";
    RegisterClassExW(&wc);

    HWND hwnd = CreateWindowW(wc.lpszClassName, L"IGT_DX12_Dummy", WS_OVERLAPPEDWINDOW,
                              0, 0, 100, 100, nullptr, nullptr, wc.hInstance, nullptr);

    IDXGIFactory4* factory = nullptr;
    ID3D12Device* device = nullptr;
    ID3D12CommandQueue* cmdQueue = nullptr;
    IDXGISwapChain* swapChain = nullptr;

    auto cleanup = [&]() {
        if (swapChain) swapChain->Release();
        if (cmdQueue) cmdQueue->Release();
        if (device) device->Release();
        if (factory) factory->Release();
        if (hwnd) DestroyWindow(hwnd);
        UnregisterClassW(wc.lpszClassName, wc.hInstance);
    };

    if (FAILED(CreateDXGIFactory1(IID_PPV_ARGS(&factory))))
    {
        IGT_LOG_ERROR("DirectX12Hook: CreateDXGIFactory1 failed");
        cleanup();
        return false;
    }

    wchar_t sysDir[MAX_PATH] = {};
    GetSystemDirectoryW(sysDir, MAX_PATH);
    std::wstring sysD3d12 = std::wstring(sysDir) + L"\\d3d12.dll";
    HMODULE hSysD3d12 = LoadLibraryW(sysD3d12.c_str());
    using PFN_D3D12CreateDevice = HRESULT(WINAPI*)(IUnknown*, D3D_FEATURE_LEVEL, REFIID, void**);
    auto fnCreate12 = hSysD3d12
        ? reinterpret_cast<PFN_D3D12CreateDevice>(GetProcAddress(hSysD3d12, "D3D12CreateDevice"))
        : nullptr;
    if (!fnCreate12 || FAILED(fnCreate12(nullptr, D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&device))))
    {
        IGT_LOG_ERROR("DirectX12Hook: D3D12CreateDevice failed");
        cleanup();
        return false;
    }

    D3D12_COMMAND_QUEUE_DESC queueDesc{};
    queueDesc.Type = D3D12_COMMAND_LIST_TYPE_DIRECT;
    queueDesc.Flags = D3D12_COMMAND_QUEUE_FLAG_NONE;
    if (FAILED(device->CreateCommandQueue(&queueDesc, IID_PPV_ARGS(&cmdQueue))))
    {
        IGT_LOG_ERROR("DirectX12Hook: CreateCommandQueue failed");
        cleanup();
        return false;
    }

    DXGI_SWAP_CHAIN_DESC scDesc{};
    scDesc.BufferCount = 2;
    scDesc.BufferDesc.Width = 100;
    scDesc.BufferDesc.Height = 100;
    scDesc.BufferDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    scDesc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    scDesc.OutputWindow = hwnd;
    scDesc.SampleDesc.Count = 1;
    scDesc.Windowed = TRUE;
    scDesc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;

    if (FAILED(factory->CreateSwapChain(cmdQueue, &scDesc, &swapChain)))
    {
        IGT_LOG_ERROR("DirectX12Hook: CreateSwapChain failed");
        cleanup();
        return false;
    }

    void** scVtable = *reinterpret_cast<void***>(swapChain);
    void** cqVtable = *reinterpret_cast<void***>(cmdQueue);

    uintptr_t presentAddr = reinterpret_cast<uintptr_t>(scVtable[8]);
    uintptr_t resizeBuffersAddr = reinterpret_cast<uintptr_t>(scVtable[13]);
    uintptr_t executeCmdListsAddr = reinterpret_cast<uintptr_t>(cqVtable[10]);

    MemoryUtils::PlaceHook(presentAddr, reinterpret_cast<uintptr_t>(PresentDetour), &presentReturnAddr_);
    MemoryUtils::PlaceHook(resizeBuffersAddr, reinterpret_cast<uintptr_t>(ResizeBuffersDetour), &resizeBuffersReturnAddr_);
    MemoryUtils::PlaceHook(executeCmdListsAddr, reinterpret_cast<uintptr_t>(ExecuteCommandListsDetour), &executeCommandListsReturnAddr_);

    IGT_LOG_INFO("DirectX12Hook: hooks installed successfully");
    cleanup();
    return true;
}
