#include "hook.h"
#include "renderer.h"
#include "memory_utils.h"
#include "logger.h"

DirectX9Hook::DirectX9Hook(DX9Renderer* renderer)
{
    renderer_ = renderer;
}

HRESULT WINAPI DirectX9Hook::EndSceneDetour(IDirect3DDevice9* pDevice)
{
    if (renderer_)
    {
        renderer_->OnEndScene(pDevice);
    }
    using EndSceneFn = HRESULT(WINAPI*)(IDirect3DDevice9*);
    return reinterpret_cast<EndSceneFn>(endSceneReturnAddr_)(pDevice);
}

HRESULT WINAPI DirectX9Hook::ResetDetour(IDirect3DDevice9* pDevice, D3DPRESENT_PARAMETERS* pPresentationParameters)
{
    if (renderer_)
    {
        renderer_->OnReset(pDevice, pPresentationParameters);
    }
    using ResetFn = HRESULT(WINAPI*)(IDirect3DDevice9*, D3DPRESENT_PARAMETERS*);
    return reinterpret_cast<ResetFn>(resetReturnAddr_)(pDevice, pPresentationParameters);
}

bool DirectX9Hook::Hook()
{
    IGT_LOG_INFO("DirectX9Hook: initializing dummy DX9 device");

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.style = CS_CLASSDC;
    wc.lpfnWndProc = DefWindowProcW;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.lpszClassName = L"IGT_DX9_DummyWindow";
    RegisterClassExW(&wc);

    HWND hwnd = CreateWindowW(wc.lpszClassName, L"IGT_DX9_Dummy", WS_OVERLAPPEDWINDOW,
                              0, 0, 100, 100, nullptr, nullptr, wc.hInstance, nullptr);

    wchar_t sysDir[MAX_PATH] = {};
    GetSystemDirectoryW(sysDir, MAX_PATH);
    std::wstring sysD3d9 = std::wstring(sysDir) + L"\\d3d9.dll";
    HMODULE hSysD3d9 = LoadLibraryW(sysD3d9.c_str());
    using PFN_Direct3DCreate9 = IDirect3D9*(WINAPI*)(UINT);
    auto fnCreate9 = hSysD3d9
        ? reinterpret_cast<PFN_Direct3DCreate9>(GetProcAddress(hSysD3d9, "Direct3DCreate9"))
        : nullptr;
    IDirect3D9* d3d9 = fnCreate9 ? fnCreate9(D3D_SDK_VERSION) : nullptr;
    if (!d3d9)
    {
        IGT_LOG_ERROR("DirectX9Hook: Direct3DCreate9 failed");
        DestroyWindow(hwnd);
        UnregisterClassW(wc.lpszClassName, wc.hInstance);
        return false;
    }

    D3DPRESENT_PARAMETERS d3dpp{};
    d3dpp.Windowed = TRUE;
    d3dpp.SwapEffect = D3DSWAPEFFECT_DISCARD;
    d3dpp.hDeviceWindow = hwnd;

    IDirect3DDevice9* device = nullptr;
    HRESULT hr = d3d9->CreateDevice(
        D3DADAPTER_DEFAULT, D3DDEVTYPE_HAL, hwnd,
        D3DCREATE_SOFTWARE_VERTEXPROCESSING, &d3dpp, &device);

    if (FAILED(hr) || !device)
    {
        IGT_LOG_ERROR("DirectX9Hook: CreateDevice failed (0x%08X)", static_cast<unsigned>(hr));
        d3d9->Release();
        DestroyWindow(hwnd);
        UnregisterClassW(wc.lpszClassName, wc.hInstance);
        return false;
    }

    void** vtable = *reinterpret_cast<void***>(device);
    uintptr_t resetAddr = reinterpret_cast<uintptr_t>(vtable[16]);
    uintptr_t endSceneAddr = reinterpret_cast<uintptr_t>(vtable[42]);

    MemoryUtils::PlaceHook(resetAddr, reinterpret_cast<uintptr_t>(ResetDetour), &resetReturnAddr_);
    MemoryUtils::PlaceHook(endSceneAddr, reinterpret_cast<uintptr_t>(EndSceneDetour), &endSceneReturnAddr_);

    device->Release();
    d3d9->Release();
    DestroyWindow(hwnd);
    UnregisterClassW(wc.lpszClassName, wc.hInstance);

    IGT_LOG_INFO("DirectX9Hook: hooks installed successfully");
    return true;
}
