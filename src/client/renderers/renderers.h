#pragma once

// Overlay renderers of the Direct3D proxies, one implementation per API (renderers/<api>.cpp).

#include "d3d.h"


namespace igt::dx {

// Draws the overlay into, and captures frames from, the swapchains of one D3D device.
class DxgiRenderer {
public:
    virtual ~DxgiRenderer() = default;

    // Called from the hooked Present, before the real one.
    virtual void Present(IDXGISwapChain* swapchain) = 0;

    // Drops every reference to the back buffers (they must be released before ResizeBuffers).
    virtual void ReleaseBackBuffers() = 0;
};

std::unique_ptr<DxgiRenderer> CreateDx10Renderer(ID3D10Device* device);
std::unique_ptr<DxgiRenderer> CreateDx11Renderer(ID3D11Device* device);
std::unique_ptr<DxgiRenderer> CreateDx12Renderer(ID3D12CommandQueue* queue);

// Typed equivalent of a TYPELESS format (views cannot be created with typeless formats).
DXGI_FORMAT TypedFormat(DXGI_FORMAT format);

// Overlay surface of a swapchain.
Surface SurfaceOf(const DXGI_SWAP_CHAIN_DESC& desc, DXGI_FORMAT render_format);

// Draws the overlay into, and captures frames from, the swapchains of one D3D9 device.
class D3D9Renderer {
public:
    virtual ~D3D9Renderer() = default;

    virtual IDirect3DDevice9* device() const = 0;

    // Called from the hooked Present, before the real one.
    virtual void Present(IDirect3DSwapChain9* swapchain) = 0;

    // D3DPOOL_DEFAULT resources must be released before Reset.
    virtual void ReleaseResources() = 0;
};

std::unique_ptr<D3D9Renderer> CreateD3D9Renderer(IDirect3DDevice9* device);

} // namespace igt::dx
