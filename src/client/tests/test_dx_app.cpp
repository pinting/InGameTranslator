// Minimal Direct3D 9/10/11/12 application for testing the proxy DLLs.
//
//   test_dx_app.exe <9|10|11|12> [frames]
//
// Renders a dark frame with a white block where test_vk_app draws its text (x 120..500,
// y 155..220 of 800x400) and presents it. It imports d3dX.dll normally, so a proxy placed next to
// the executable is loaded instead of the system DLL. Falls back to WARP without a GPU.

#include <windows.h>
#include <d3d9.h>
#include <d3d10_1.h>
#include <d3d11.h>
#include <d3d12.h>
#include <dxgi1_4.h>
#include <wrl/client.h>

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <type_traits>
#include <utility>
#include <vector>

using Microsoft::WRL::ComPtr;

namespace {

constexpr UINT kW = 800, kH = 400;
constexpr RECT kBlock = {120, 155, 500, 220};
constexpr float kBg[4] = {0.08f, 0.10f, 0.20f, 1.0f};

#define CHECK(expr)                                                                                \
    do {                                                                                           \
        const HRESULT hr_ = (expr);                                                                \
        if (FAILED(hr_)) {                                                                         \
            std::fprintf(stderr, "%s failed: 0x%08lx\n", #expr, static_cast<unsigned long>(hr_)); \
            std::exit(1);                                                                          \
        }                                                                                          \
    } while (0)

HWND CreateTestWindow() {
    WNDCLASSW wc{};
    wc.lpfnWndProc = DefWindowProcW;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.lpszClassName = L"IgtTestDx";
    RegisterClassW(&wc);
    RECT r{0, 0, LONG(kW), LONG(kH)};
    AdjustWindowRect(&r, WS_OVERLAPPEDWINDOW, FALSE);
    HWND hwnd = CreateWindowW(wc.lpszClassName, L"IGT D3D test", WS_OVERLAPPEDWINDOW | WS_VISIBLE, 40, 40,
                              r.right - r.left, r.bottom - r.top, nullptr, nullptr, wc.hInstance, nullptr);
    return hwnd;
}

void PumpMessages() {
    MSG msg;
    while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
}

DXGI_SWAP_CHAIN_DESC SwapChainDesc(HWND hwnd, UINT buffers, DXGI_SWAP_EFFECT effect) {
    DXGI_SWAP_CHAIN_DESC d{};
    d.BufferCount = buffers;
    d.BufferDesc = {kW, kH, {60, 1}, DXGI_FORMAT_R8G8B8A8_UNORM};
    d.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    d.OutputWindow = hwnd;
    d.SampleDesc.Count = 1;
    d.Windowed = TRUE;
    d.SwapEffect = effect;
    return d;
}

std::vector<uint32_t> WhitePixels() {
    return std::vector<uint32_t>(size_t(kBlock.right - kBlock.left) * (kBlock.bottom - kBlock.top), 0xFFFFFFFFu);
}

int Run9(HWND hwnd, int frames) {
    ComPtr<IDirect3D9> d3d(Direct3DCreate9(D3D_SDK_VERSION));
    if (!d3d) return 1;
    D3DPRESENT_PARAMETERS pp{};
    pp.Windowed = TRUE;
    pp.SwapEffect = D3DSWAPEFFECT_DISCARD;
    pp.BackBufferFormat = D3DFMT_X8R8G8B8;
    pp.BackBufferWidth = kW;
    pp.BackBufferHeight = kH;
    pp.hDeviceWindow = hwnd;
    ComPtr<IDirect3DDevice9> dev;
    CHECK(d3d->CreateDevice(D3DADAPTER_DEFAULT, D3DDEVTYPE_HAL, hwnd, D3DCREATE_SOFTWARE_VERTEXPROCESSING, &pp,
                            &dev));
    const D3DRECT block{kBlock.left, kBlock.top, kBlock.right, kBlock.bottom};
    for (int i = 0; i < frames; ++i) {
        PumpMessages();
        dev->Clear(0, nullptr, D3DCLEAR_TARGET, D3DCOLOR_COLORVALUE(kBg[0], kBg[1], kBg[2], 1), 1.0f, 0);
        dev->Clear(1, &block, D3DCLEAR_TARGET, D3DCOLOR_XRGB(255, 255, 255), 1.0f, 0);
        dev->BeginScene();
        dev->EndScene();
        CHECK(dev->Present(nullptr, nullptr, nullptr, nullptr));
        Sleep(25);
    }
    return 0;
}

template <typename Device, typename Texture, typename TexDesc, typename Usage>
ComPtr<Texture> MakeWhiteTexture(Device* create, Usage usage) {
    const auto pixels = WhitePixels();
    TexDesc td{};
    td.Width = kBlock.right - kBlock.left;
    td.Height = kBlock.bottom - kBlock.top;
    td.MipLevels = 1;
    td.ArraySize = 1;
    td.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    td.SampleDesc.Count = 1;
    td.Usage = usage;
    typename std::conditional<std::is_same<Texture, ID3D11Texture2D>::value, D3D11_SUBRESOURCE_DATA,
                              D3D10_SUBRESOURCE_DATA>::type init{pixels.data(), td.Width * 4, 0};
    ComPtr<Texture> tex;
    CHECK(create->CreateTexture2D(&td, &init, &tex));
    return tex;
}

int Run10(HWND hwnd, int frames) {
    DXGI_SWAP_CHAIN_DESC scd = SwapChainDesc(hwnd, 1, DXGI_SWAP_EFFECT_DISCARD);
    ComPtr<IDXGISwapChain> sc;
    ComPtr<ID3D10Device> dev;
    if (FAILED(D3D10CreateDeviceAndSwapChain(nullptr, D3D10_DRIVER_TYPE_HARDWARE, nullptr, 0, D3D10_SDK_VERSION,
                                             &scd, &sc, &dev))) {
        CHECK(D3D10CreateDeviceAndSwapChain(nullptr, D3D10_DRIVER_TYPE_WARP, nullptr, 0, D3D10_SDK_VERSION, &scd,
                                            &sc, &dev));
    }
    ComPtr<ID3D10Texture2D> back;
    CHECK(sc->GetBuffer(0, IID_PPV_ARGS(&back)));
    ComPtr<ID3D10RenderTargetView> rtv;
    CHECK(dev->CreateRenderTargetView(back.Get(), nullptr, &rtv));
    auto white = MakeWhiteTexture<ID3D10Device, ID3D10Texture2D, D3D10_TEXTURE2D_DESC>(dev.Get(),
                                                                                    D3D10_USAGE_DEFAULT);
    for (int i = 0; i < frames; ++i) {
        PumpMessages();
        dev->ClearRenderTargetView(rtv.Get(), kBg);
        dev->CopySubresourceRegion(back.Get(), 0, kBlock.left, kBlock.top, 0, white.Get(), 0, nullptr);
        CHECK(sc->Present(0, 0));
        Sleep(25);
    }
    return 0;
}

int Run11(HWND hwnd, int frames) {
    // Flip model with two buffers, like most modern D3D11 games.
    DXGI_SWAP_CHAIN_DESC scd = SwapChainDesc(hwnd, 2, DXGI_SWAP_EFFECT_FLIP_DISCARD);
    ComPtr<IDXGISwapChain> sc;
    ComPtr<ID3D11Device> dev;
    ComPtr<ID3D11DeviceContext> ctx;
    if (FAILED(D3D11CreateDeviceAndSwapChain(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0, nullptr, 0,
                                             D3D11_SDK_VERSION, &scd, &sc, &dev, nullptr, &ctx))) {
        CHECK(D3D11CreateDeviceAndSwapChain(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, nullptr, 0, D3D11_SDK_VERSION,
                                            &scd, &sc, &dev, nullptr, &ctx));
    }
    auto white = MakeWhiteTexture<ID3D11Device, ID3D11Texture2D, D3D11_TEXTURE2D_DESC>(dev.Get(),
                                                                                    D3D11_USAGE_DEFAULT);
    for (int i = 0; i < frames; ++i) {
        PumpMessages();
        ComPtr<ID3D11Texture2D> back;
        CHECK(sc->GetBuffer(0, IID_PPV_ARGS(&back)));
        ComPtr<ID3D11RenderTargetView> rtv;
        CHECK(dev->CreateRenderTargetView(back.Get(), nullptr, &rtv));
        ctx->ClearRenderTargetView(rtv.Get(), kBg);
        ctx->CopySubresourceRegion(back.Get(), 0, kBlock.left, kBlock.top, 0, white.Get(), 0, nullptr);
        CHECK(sc->Present(0, 0));
        if (i == frames / 2) { // exercise ResizeBuffers (all references must be released)
            back.Reset();
            rtv.Reset();
            ctx->ClearState();
            CHECK(sc->ResizeBuffers(0, 0, 0, DXGI_FORMAT_UNKNOWN, 0));
            std::printf("Resized swapchain\n");
        }
        Sleep(25);
    }
    return 0;
}

int Run12(HWND hwnd, int frames) {
    ComPtr<IDXGIFactory4> factory;
    CHECK(CreateDXGIFactory1(IID_PPV_ARGS(&factory)));
    ComPtr<ID3D12Device> dev;
    if (FAILED(D3D12CreateDevice(nullptr, D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&dev)))) {
        ComPtr<IDXGIAdapter> warp;
        CHECK(factory->EnumWarpAdapter(IID_PPV_ARGS(&warp)));
        CHECK(D3D12CreateDevice(warp.Get(), D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&dev)));
    }
    D3D12_COMMAND_QUEUE_DESC qd{D3D12_COMMAND_LIST_TYPE_DIRECT};
    ComPtr<ID3D12CommandQueue> queue;
    CHECK(dev->CreateCommandQueue(&qd, IID_PPV_ARGS(&queue)));

    constexpr UINT kBuffers = 3;
    DXGI_SWAP_CHAIN_DESC scd = SwapChainDesc(hwnd, kBuffers, DXGI_SWAP_EFFECT_FLIP_DISCARD);
    ComPtr<IDXGISwapChain> sc0;
    CHECK(factory->CreateSwapChain(queue.Get(), &scd, &sc0));
    ComPtr<IDXGISwapChain3> sc;
    CHECK(sc0.As(&sc));

    D3D12_DESCRIPTOR_HEAP_DESC hd{D3D12_DESCRIPTOR_HEAP_TYPE_RTV, kBuffers};
    ComPtr<ID3D12DescriptorHeap> heap;
    CHECK(dev->CreateDescriptorHeap(&hd, IID_PPV_ARGS(&heap)));
    const UINT step = dev->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_RTV);
    ComPtr<ID3D12Resource> buffers[kBuffers];
    ComPtr<ID3D12CommandAllocator> allocators[kBuffers];
    for (UINT i = 0; i < kBuffers; ++i) {
        CHECK(sc->GetBuffer(i, IID_PPV_ARGS(&buffers[i])));
        D3D12_CPU_DESCRIPTOR_HANDLE h = heap->GetCPUDescriptorHandleForHeapStart();
        h.ptr += SIZE_T(i) * step;
        dev->CreateRenderTargetView(buffers[i].Get(), nullptr, h);
        CHECK(dev->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&allocators[i])));
    }
    ComPtr<ID3D12GraphicsCommandList> list;
    CHECK(dev->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, allocators[0].Get(), nullptr,
                                 IID_PPV_ARGS(&list)));
    list->Close();
    ComPtr<ID3D12Fence> fence;
    CHECK(dev->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence)));
    HANDLE event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    UINT64 value = 0;
    UINT64 slot_value[kBuffers] = {};

    const float white[4] = {1, 1, 1, 1};
    const D3D12_RECT block = kBlock;
    for (int i = 0; i < frames; ++i) {
        PumpMessages();
        const UINT idx = sc->GetCurrentBackBufferIndex();
        if (fence->GetCompletedValue() < slot_value[idx]) {
            fence->SetEventOnCompletion(slot_value[idx], event);
            WaitForSingleObject(event, INFINITE);
        }
        allocators[idx]->Reset();
        list->Reset(allocators[idx].Get(), nullptr);
        D3D12_RESOURCE_BARRIER b{};
        b.Transition = {buffers[idx].Get(), D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, D3D12_RESOURCE_STATE_PRESENT,
                        D3D12_RESOURCE_STATE_RENDER_TARGET};
        list->ResourceBarrier(1, &b);
        D3D12_CPU_DESCRIPTOR_HANDLE h = heap->GetCPUDescriptorHandleForHeapStart();
        h.ptr += SIZE_T(idx) * step;
        list->ClearRenderTargetView(h, kBg, 0, nullptr);
        list->ClearRenderTargetView(h, white, 1, &block);
        std::swap(b.Transition.StateBefore, b.Transition.StateAfter);
        list->ResourceBarrier(1, &b);
        list->Close();
        ID3D12CommandList* lists[] = {list.Get()};
        queue->ExecuteCommandLists(1, lists);
        CHECK(sc->Present(0, 0));
        queue->Signal(fence.Get(), ++value);
        slot_value[idx] = value;
        Sleep(25);
    }
    queue->Signal(fence.Get(), ++value);
    fence->SetEventOnCompletion(value, event);
    WaitForSingleObject(event, INFINITE);
    CloseHandle(event);
    return 0;
}

} // namespace

int main(int argc, char** argv) {
    const int api = argc > 1 ? std::atoi(argv[1]) : 11;
    const int frames = argc > 2 ? std::atoi(argv[2]) : 200;
    HWND hwnd = CreateTestWindow();
    int rc = 1;
    switch (api) {
        case 9: rc = Run9(hwnd, frames); break;
        case 10: rc = Run10(hwnd, frames); break;
        case 11: rc = Run11(hwnd, frames); break;
        case 12: rc = Run12(hwnd, frames); break;
        default: std::fprintf(stderr, "usage: test_dx_app <9|10|11|12> [frames]\n");
    }
    std::printf("test_dx_app D3D%d finished: %d\n", api, rc);
    DestroyWindow(hwnd);
    return rc;
}
