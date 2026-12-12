// DXGI hooks: IDXGISwapChain::Present/Present1/ResizeBuffers/ResizeBuffers1.
// One detour serves D3D10, D3D11 and D3D12; the API is identified from swapchain->GetDevice().

#include "renderers/renderers.h"

#include "logger.h"

#include <chrono>
#include <mutex>
#include <utility>

namespace igt::dx {

namespace {

using PresentFn = HRESULT(STDMETHODCALLTYPE*)(IDXGISwapChain*, UINT, UINT);
using Present1Fn = HRESULT(STDMETHODCALLTYPE*)(IDXGISwapChain1*, UINT, UINT, const DXGI_PRESENT_PARAMETERS*);
using ResizeBuffersFn = HRESULT(STDMETHODCALLTYPE*)(IDXGISwapChain*, UINT, UINT, UINT, DXGI_FORMAT, UINT);
using ResizeBuffers1Fn = HRESULT(STDMETHODCALLTYPE*)(IDXGISwapChain3*, UINT, UINT, UINT, DXGI_FORMAT, const UINT*,
                                                     IUnknown* const*);

// DXGI implements swapchains with different classes (e.g. for D3D11 devices and D3D12 queues),
// so each dummy swapchain contributes its own vtable; identical functions are hooked once.
struct Originals {
    PresentFn present = nullptr;
    Present1Fn present1 = nullptr;
    ResizeBuffersFn resize_buffers = nullptr;
    ResizeBuffers1Fn resize_buffers1 = nullptr;
};
constexpr int kImplementations = 2; // 0: from a D3D11 device, 1: from a D3D12 queue
Originals g_original[kImplementations];

// Deliberately leaked: at process exit the D3D runtime is already gone, so nothing may be destroyed.
std::unique_ptr<DxgiRenderer>& g_renderer = *new std::unique_ptr<DxgiRenderer>;
ComPtr<IUnknown>& g_renderer_identity = *new ComPtr<IUnknown>;
IDXGISwapChain* g_swapchain = nullptr; // the swapchain the overlay is drawn on (not owned)
uint64_t g_swapchain_area = 0;
std::chrono::steady_clock::time_point g_swapchain_seen;

// D3D12 swapchains do not reveal their command queue, so the game's direct queues are picked up
// from ExecuteCommandLists and matched to the swapchain's device.
using ExecuteCommandListsFn = void(STDMETHODCALLTYPE*)(ID3D12CommandQueue*, UINT, ID3D12CommandList* const*);
ExecuteCommandListsFn g_execute_command_lists = nullptr;
std::mutex g_queue_mutex;
ID3D12CommandQueue* g_last_seen_queue = nullptr;          // cheap identity check on the hot path
ComPtr<ID3D12CommandQueue>& g_direct_queue = *new ComPtr<ID3D12CommandQueue>;

void STDMETHODCALLTYPE ExecuteCommandListsDetour(ID3D12CommandQueue* queue, UINT count,
                                                 ID3D12CommandList* const* lists) {
    if (queue != g_last_seen_queue && queue->GetDesc().Type == D3D12_COMMAND_LIST_TYPE_DIRECT) {
        std::lock_guard<std::mutex> lock(g_queue_mutex);
        g_last_seen_queue = queue;
        g_direct_queue = queue;
    }
    g_execute_command_lists(queue, count, lists);
}

ComPtr<ID3D12CommandQueue> DirectQueueOf(ID3D12Device* device) {
    std::lock_guard<std::mutex> lock(g_queue_mutex);
    ComPtr<ID3D12Device> owner;
    if (g_direct_queue && SUCCEEDED(g_direct_queue->GetDevice(IID_PPV_ARGS(&owner))) && owner.Get() == device) {
        return g_direct_queue;
    }
    return nullptr;
}

std::unique_ptr<DxgiRenderer> CreateRendererFor(IDXGISwapChain* sc) {
    // D3D10 first: modern Windows layers D3D10 on D3D11, so D3D10 devices also expose
    // ID3D11Device, while D3D11 devices do not expose ID3D10Device.
    ComPtr<ID3D10Device> d3d10;
    if (SUCCEEDED(sc->GetDevice(IID_PPV_ARGS(&d3d10)))) return CreateDx10Renderer(d3d10.Get());
    ComPtr<ID3D11Device> d3d11;
    if (SUCCEEDED(sc->GetDevice(IID_PPV_ARGS(&d3d11)))) return CreateDx11Renderer(d3d11.Get());
    ComPtr<ID3D12Device> d3d12;
    if (SUCCEEDED(sc->GetDevice(IID_PPV_ARGS(&d3d12)))) {
        if (ComPtr<ID3D12CommandQueue> queue = DirectQueueOf(d3d12.Get())) return CreateDx12Renderer(queue.Get());
        return nullptr; // its queue has not executed anything yet: try again next frame
    }
    static bool warned = false;
    if (!std::exchange(warned, true)) IGT_LOG_WARN("Swapchain belongs to no supported device");
    return nullptr;
}

// Identity of the device a swapchain renders with (changes when the game recreates it).
ComPtr<IUnknown> DeviceIdentity(IDXGISwapChain* sc) {
    ComPtr<IUnknown> identity;
    sc->GetDevice(IID_PPV_ARGS(&identity));
    return identity;
}

// Games may present several swapchains (launchers, video players, tool windows): the overlay
// follows the largest one, or whichever presents once the current one has gone quiet.
bool ShouldDrawOn(IDXGISwapChain* sc) {
    const auto now = std::chrono::steady_clock::now();
    DXGI_SWAP_CHAIN_DESC desc{};
    if (FAILED(sc->GetDesc(&desc))) return false;
    const uint64_t area = uint64_t(desc.BufferDesc.Width) * desc.BufferDesc.Height;
    if (sc != g_swapchain) {
        const bool stale = now - g_swapchain_seen > std::chrono::seconds(1);
        if (g_swapchain && !stale && area <= g_swapchain_area) return false;
        if (g_renderer) g_renderer->ReleaseBackBuffers();
        g_swapchain = sc;
    }
    g_swapchain_area = area;
    g_swapchain_seen = now;
    return true;
}

void OnPresent(IDXGISwapChain* sc, UINT flags) {
    if (flags & DXGI_PRESENT_TEST) return;
    static bool logged = false;
    if (!std::exchange(logged, true)) IGT_LOG_INFO("First DXGI present intercepted");
    std::lock_guard<std::recursive_mutex> lock(PresentMutex());
    if (ShouldDrawOn(sc)) {
        const ComPtr<IUnknown> identity = DeviceIdentity(sc);
        if (g_renderer && identity != g_renderer_identity) g_renderer.reset(); // device recreated
        if (!g_renderer) {
            g_renderer = CreateRendererFor(sc);
            g_renderer_identity = g_renderer ? identity : nullptr;
        }
        if (g_renderer) g_renderer->Present(sc);
    }
}

void BeforeResize(IDXGISwapChain* sc) {
    std::lock_guard<std::recursive_mutex> lock(PresentMutex());
    if (g_renderer && sc == g_swapchain) g_renderer->ReleaseBackBuffers();
}

template <int I>
HRESULT STDMETHODCALLTYPE PresentDetour(IDXGISwapChain* sc, UINT sync, UINT flags) {
    ReentryGuard guard;
    if (guard.outermost) OnPresent(sc, flags);
    return g_original[I].present(sc, sync, flags);
}

template <int I>
HRESULT STDMETHODCALLTYPE Present1Detour(IDXGISwapChain1* sc, UINT sync, UINT flags,
                                         const DXGI_PRESENT_PARAMETERS* params) {
    ReentryGuard guard;
    if (guard.outermost) OnPresent(sc, flags);
    return g_original[I].present1(sc, sync, flags, params);
}

template <int I>
HRESULT STDMETHODCALLTYPE ResizeBuffersDetour(IDXGISwapChain* sc, UINT count, UINT w, UINT h, DXGI_FORMAT format,
                                              UINT flags) {
    BeforeResize(sc);
    return g_original[I].resize_buffers(sc, count, w, h, format, flags);
}

template <int I>
HRESULT STDMETHODCALLTYPE ResizeBuffers1Detour(IDXGISwapChain3* sc, UINT count, UINT w, UINT h, DXGI_FORMAT format,
                                               const UINT* node_masks, IUnknown* const* queues) {
    BeforeResize(sc);
    return g_original[I].resize_buffers1(sc, count, w, h, format, node_masks, queues);
}

template <int I>
bool HookSwapChain(IDXGISwapChain* sc) {
    Originals& o = g_original[I];
    bool ok = Hook(VTableEntry(sc, 8), &PresentDetour<I>, o.present, "IDXGISwapChain::Present") &&
              Hook(VTableEntry(sc, 13), &ResizeBuffersDetour<I>, o.resize_buffers, "IDXGISwapChain::ResizeBuffers");
    if (ComPtr<IDXGISwapChain1> sc1; ok && SUCCEEDED(sc->QueryInterface(IID_PPV_ARGS(&sc1)))) {
        ok = Hook(VTableEntry(sc1.Get(), 22), &Present1Detour<I>, o.present1, "IDXGISwapChain1::Present1");
    }
    if (ComPtr<IDXGISwapChain3> sc3; ok && SUCCEEDED(sc->QueryInterface(IID_PPV_ARGS(&sc3)))) {
        ok = Hook(VTableEntry(sc3.Get(), 39), &ResizeBuffers1Detour<I>, o.resize_buffers1,
                  "IDXGISwapChain3::ResizeBuffers1");
    }
    return ok;
}

DXGI_SWAP_CHAIN_DESC DummyDesc(HWND hwnd, DXGI_SWAP_EFFECT effect, UINT buffers) {
    DXGI_SWAP_CHAIN_DESC desc{};
    desc.BufferCount = buffers;
    desc.BufferDesc.Width = 64;
    desc.BufferDesc.Height = 64;
    desc.BufferDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    desc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    desc.OutputWindow = hwnd;
    desc.SampleDesc.Count = 1;
    desc.Windowed = TRUE;
    desc.SwapEffect = effect;
    return desc;
}

// The swapchain class used for D3D11 (and D3D10) devices.
bool HookD3D11SwapChain(HWND hwnd) {
    using CreateFn = decltype(&D3D11CreateDeviceAndSwapChain);
    HMODULE d3d11 = LoadSystemLibrary(L"d3d11.dll");
    auto create = d3d11 ? reinterpret_cast<CreateFn>(GetProcAddress(d3d11, "D3D11CreateDeviceAndSwapChain")) : nullptr;
    if (!create) return false;
    DXGI_SWAP_CHAIN_DESC desc = DummyDesc(hwnd, DXGI_SWAP_EFFECT_DISCARD, 1);
    ComPtr<IDXGISwapChain> sc;
    ComPtr<ID3D11Device> device;
    for (D3D_DRIVER_TYPE type : {D3D_DRIVER_TYPE_HARDWARE, D3D_DRIVER_TYPE_WARP}) {
        if (SUCCEEDED(create(nullptr, type, nullptr, 0, nullptr, 0, D3D11_SDK_VERSION, &desc, &sc, &device, nullptr,
                             nullptr))) {
            return HookSwapChain<0>(sc.Get());
        }
    }
    IGT_LOG_ERROR("Dummy D3D11 swapchain creation failed");
    return false;
}

// The swapchain class used for D3D12 command queues (optional: needs D3D12 support).
bool HookD3D12SwapChain(HWND hwnd) {
    using CreateDeviceFn = decltype(&D3D12CreateDevice);
    using CreateFactoryFn = HRESULT(WINAPI*)(REFIID, void**);
    HMODULE d3d12 = LoadSystemLibrary(L"d3d12.dll");
    HMODULE dxgi = LoadSystemLibrary(L"dxgi.dll");
    auto create_device = d3d12 ? reinterpret_cast<CreateDeviceFn>(GetProcAddress(d3d12, "D3D12CreateDevice")) : nullptr;
    auto create_factory = dxgi ? reinterpret_cast<CreateFactoryFn>(GetProcAddress(dxgi, "CreateDXGIFactory1")) : nullptr;
    ComPtr<IDXGIFactory4> factory;
    if (!create_device || !create_factory || FAILED(create_factory(IID_PPV_ARGS(&factory)))) return false;

    ComPtr<ID3D12Device> device;
    if (FAILED(create_device(nullptr, D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&device)))) {
        ComPtr<IDXGIAdapter> warp;
        if (FAILED(factory->EnumWarpAdapter(IID_PPV_ARGS(&warp))) ||
            FAILED(create_device(warp.Get(), D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&device)))) {
            return false;
        }
    }
    D3D12_COMMAND_QUEUE_DESC qd{D3D12_COMMAND_LIST_TYPE_DIRECT};
    ComPtr<ID3D12CommandQueue> queue;
    DXGI_SWAP_CHAIN_DESC desc = DummyDesc(hwnd, DXGI_SWAP_EFFECT_FLIP_DISCARD, 2);
    ComPtr<IDXGISwapChain> sc;
    if (FAILED(device->CreateCommandQueue(&qd, IID_PPV_ARGS(&queue))) ||
        FAILED(factory->CreateSwapChain(queue.Get(), &desc, &sc))) {
        return false;
    }
    return HookSwapChain<1>(sc.Get()) &&
           Hook(VTableEntry(queue.Get(), 10), &ExecuteCommandListsDetour, g_execute_command_lists,
                "ID3D12CommandQueue::ExecuteCommandLists");
}

} // namespace

DXGI_FORMAT TypedFormat(DXGI_FORMAT format) {
    switch (format) {
        case DXGI_FORMAT_R8G8B8A8_TYPELESS: return DXGI_FORMAT_R8G8B8A8_UNORM;
        case DXGI_FORMAT_B8G8R8A8_TYPELESS: return DXGI_FORMAT_B8G8R8A8_UNORM;
        case DXGI_FORMAT_B8G8R8X8_TYPELESS: return DXGI_FORMAT_B8G8R8X8_UNORM;
        case DXGI_FORMAT_R10G10B10A2_TYPELESS: return DXGI_FORMAT_R10G10B10A2_UNORM;
        case DXGI_FORMAT_R16G16B16A16_TYPELESS: return DXGI_FORMAT_R16G16B16A16_FLOAT;
        default: return format;
    }
}

Surface SurfaceOf(const DXGI_SWAP_CHAIN_DESC& desc, DXGI_FORMAT render_format) {
    return {desc.BufferDesc.Width, desc.BufferDesc.Height, IsLinearTarget(render_format), desc.OutputWindow};
}

bool InstallDxgiHooks() {
    // Throwaway devices + swapchains expose the DXGI swapchain vtables. The windows must differ:
    // a flip-model swapchain cannot share a window with another swapchain.
    DummyWindow window11, window12;
    if (!HookD3D11SwapChain(window11.hwnd())) return false;
    if (!HookD3D12SwapChain(window12.hwnd())) IGT_LOG_INFO("D3D12 unavailable: D3D12 swapchains not hooked");
    return true;
}

} // namespace igt::dx
