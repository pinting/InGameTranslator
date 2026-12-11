#pragma once

#include "d3d_renderer.h"
#include "config.h"
#include "input.h"
#include "translate_client.h"

#include <d3d12.h>
#include <dxgi1_4.h>
#include <chrono>
#include <cstdint>
#include <memory>
#include <vector>

class DX12Renderer : public ID3DRenderer
{
public:
    DX12Renderer();
    ~DX12Renderer();

    void OnPresent(IDXGISwapChain* pThis, UINT syncInterval, UINT flags) override;
    void OnResizeBuffers(IDXGISwapChain* pThis, UINT bufferCount, UINT width, UINT height, DXGI_FORMAT newFormat, UINT swapChainFlags) override;
    void SetCommandQueue(ID3D12CommandQueue* commandQueue) override;

private:
    struct FrameContext
    {
        ID3D12CommandAllocator* command_allocator = nullptr;
        ID3D12Resource* backbuffer = nullptr;
        D3D12_CPU_DESCRIPTOR_HANDLE rtv_handle{};
        uint64_t fence_value = 0;
    };

    bool EnsureInit(IDXGISwapChain* swapChain);
    void ReleaseSwapChainResources();
    void WaitForGpu();
    void CaptureFrameIfDue(IDXGISwapChain3* swapChain3, uint32_t bufferIndex);
    void RenderImGui(const igt::ClientSnapshot& snap, const igt::InputActions& acts, float dt);

    igt::Config cfg_;
    std::unique_ptr<igt::TranslateClient> translator_;
    std::unique_ptr<igt::InputController> input_;

    ID3D12CommandQueue* command_queue_ = nullptr;
    ID3D12Device* device_ = nullptr;
    ID3D12DescriptorHeap* rtv_heap_ = nullptr;
    ID3D12DescriptorHeap* srv_heap_ = nullptr;
    ID3D12GraphicsCommandList* cmd_list_ = nullptr;
    ID3D12Fence* fence_ = nullptr;
    HANDLE fence_event_ = nullptr;
    uint64_t fence_value_ = 0;

    std::vector<FrameContext> frames_;
    uint32_t width_ = 0;
    uint32_t height_ = 0;
    DXGI_FORMAT format_ = DXGI_FORMAT_UNKNOWN;
    HWND hwnd_ = nullptr;
    bool imgui_initialized_ = false;

    ID3D12Resource* readback_buffer_ = nullptr;
    uint64_t readback_size_ = 0;

    igt::GuiMode gui_mode_ = igt::GuiMode::ImGuiFeed;
    bool auto_scan_ = true;
    bool show_source_ = true;
    bool show_overlay_ = true;
    bool interactive_ = false;
    bool pending_manual_scan_ = false;
    uint64_t frames_skipped_diff_ = 0;

    std::chrono::steady_clock::time_point last_frame_time_;
    std::chrono::steady_clock::time_point last_scan_time_;

    std::vector<uint8_t> prev_luma_;
    uint32_t prev_luma_w_ = 0;
    uint32_t prev_luma_h_ = 0;
};
