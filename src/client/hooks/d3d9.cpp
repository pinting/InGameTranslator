// D3D9 hooks: IDirect3DDevice9::Present/Reset, IDirect3DDevice9Ex::PresentEx/ResetEx and
// IDirect3DSwapChain9::Present.

#include "renderers/renderers.h"

#include "logger.h"

namespace igt::dx {

namespace {

using PresentFn = HRESULT(STDMETHODCALLTYPE*)(IDirect3DDevice9*, const RECT*, const RECT*, HWND, const RGNDATA*);
using ResetFn = HRESULT(STDMETHODCALLTYPE*)(IDirect3DDevice9*, D3DPRESENT_PARAMETERS*);
using PresentExFn = HRESULT(STDMETHODCALLTYPE*)(IDirect3DDevice9Ex*, const RECT*, const RECT*, HWND,
                                                const RGNDATA*, DWORD);
using ResetExFn = HRESULT(STDMETHODCALLTYPE*)(IDirect3DDevice9Ex*, D3DPRESENT_PARAMETERS*, D3DDISPLAYMODEEX*);
using SwapChainPresentFn = HRESULT(STDMETHODCALLTYPE*)(IDirect3DSwapChain9*, const RECT*, const RECT*, HWND,
                                                       const RGNDATA*, DWORD);

PresentFn g_present = nullptr;
ResetFn g_reset = nullptr;
PresentExFn g_present_ex = nullptr;
ResetExFn g_reset_ex = nullptr;
SwapChainPresentFn g_swapchain_present = nullptr;

// Deliberately leaked: at process exit the D3D runtime is already gone, so nothing may be destroyed.
std::unique_ptr<D3D9Renderer>& g_renderer = *new std::unique_ptr<D3D9Renderer>;

void OnPresent(IDirect3DDevice9* device, IDirect3DSwapChain9* swapchain) {
    std::lock_guard<std::recursive_mutex> lock(PresentMutex());
    if (g_renderer && g_renderer->device() != device) g_renderer.reset();
    if (!g_renderer) g_renderer = CreateD3D9Renderer(device);
    ComPtr<IDirect3DSwapChain9> implicit;
    if (!swapchain && SUCCEEDED(device->GetSwapChain(0, &implicit))) swapchain = implicit.Get();
    if (swapchain) g_renderer->Present(swapchain);
}

void BeforeReset(IDirect3DDevice9* device) {
    std::lock_guard<std::recursive_mutex> lock(PresentMutex());
    if (g_renderer && g_renderer->device() == device) g_renderer->ReleaseResources();
}

HRESULT STDMETHODCALLTYPE PresentDetour(IDirect3DDevice9* d, const RECT* src, const RECT* dst, HWND wnd,
                                        const RGNDATA* dirty) {
    ReentryGuard guard;
    if (guard.outermost) OnPresent(d, nullptr);
    return g_present(d, src, dst, wnd, dirty);
}

HRESULT STDMETHODCALLTYPE PresentExDetour(IDirect3DDevice9Ex* d, const RECT* src, const RECT* dst, HWND wnd,
                                          const RGNDATA* dirty, DWORD flags) {
    ReentryGuard guard;
    if (guard.outermost) OnPresent(d, nullptr);
    return g_present_ex(d, src, dst, wnd, dirty, flags);
}

HRESULT STDMETHODCALLTYPE SwapChainPresentDetour(IDirect3DSwapChain9* sc, const RECT* src, const RECT* dst,
                                                 HWND wnd, const RGNDATA* dirty, DWORD flags) {
    ReentryGuard guard;
    ComPtr<IDirect3DDevice9> device;
    if (guard.outermost && SUCCEEDED(sc->GetDevice(&device))) OnPresent(device.Get(), sc);
    return g_swapchain_present(sc, src, dst, wnd, dirty, flags);
}

HRESULT STDMETHODCALLTYPE ResetDetour(IDirect3DDevice9* d, D3DPRESENT_PARAMETERS* pp) {
    BeforeReset(d);
    return g_reset(d, pp);
}

HRESULT STDMETHODCALLTYPE ResetExDetour(IDirect3DDevice9Ex* d, D3DPRESENT_PARAMETERS* pp, D3DDISPLAYMODEEX* mode) {
    BeforeReset(d);
    return g_reset_ex(d, pp, mode);
}

} // namespace

bool InstallD3D9Hooks() {
    using CreateExFn = HRESULT(WINAPI*)(UINT, IDirect3D9Ex**);
    HMODULE d3d9 = LoadSystemLibrary(L"d3d9.dll");
    auto create_ex = d3d9 ? reinterpret_cast<CreateExFn>(GetProcAddress(d3d9, "Direct3DCreate9Ex")) : nullptr;
    ComPtr<IDirect3D9Ex> d3d;
    if (!create_ex || FAILED(create_ex(D3D_SDK_VERSION, &d3d))) {
        IGT_LOG_ERROR("Direct3DCreate9Ex unavailable");
        return false;
    }

    DummyWindow window;
    D3DPRESENT_PARAMETERS pp{};
    pp.Windowed = TRUE;
    pp.SwapEffect = D3DSWAPEFFECT_DISCARD;
    pp.BackBufferFormat = D3DFMT_UNKNOWN;
    pp.hDeviceWindow = window.hwnd();
    ComPtr<IDirect3DDevice9Ex> device;
    HRESULT hr = E_FAIL;
    for (D3DDEVTYPE type : {D3DDEVTYPE_HAL, D3DDEVTYPE_REF, D3DDEVTYPE_NULLREF}) {
        hr = d3d->CreateDeviceEx(D3DADAPTER_DEFAULT, type, window.hwnd(),
                                 D3DCREATE_SOFTWARE_VERTEXPROCESSING | D3DCREATE_DISABLE_DRIVER_MANAGEMENT, &pp,
                                 nullptr, &device);
        if (SUCCEEDED(hr)) break;
    }
    if (FAILED(hr)) {
        IGT_LOG_ERROR("Dummy D3D9 device creation failed (0x%08lx)", static_cast<unsigned long>(hr));
        return false;
    }
    ComPtr<IDirect3DSwapChain9> swapchain;
    device->GetSwapChain(0, &swapchain);

    // Device9 and Device9Ex share one implementation, so these cover plain D3D9 devices too.
    bool ok = Hook(VTableEntry(device.Get(), 16), &ResetDetour, g_reset, "IDirect3DDevice9::Reset") &&
              Hook(VTableEntry(device.Get(), 17), &PresentDetour, g_present, "IDirect3DDevice9::Present") &&
              Hook(VTableEntry(device.Get(), 121), &PresentExDetour, g_present_ex,
                   "IDirect3DDevice9Ex::PresentEx") &&
              Hook(VTableEntry(device.Get(), 132), &ResetExDetour, g_reset_ex, "IDirect3DDevice9Ex::ResetEx");
    if (ok && swapchain) {
        ok = Hook(VTableEntry(swapchain.Get(), 3), &SwapChainPresentDetour, g_swapchain_present,
                  "IDirect3DSwapChain9::Present");
    }
    return ok;
}

} // namespace igt::dx
