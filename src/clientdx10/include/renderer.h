#pragma once

#include "config.h"
#include "input.h"
#include "translate_client.h"

#include <d3d10.h>
#include <dxgi.h>
#include <chrono>
#include <cstdint>
#include <memory>
#include <vector>

class DX10Renderer
{
public:
    DX10Renderer();
    ~DX10Renderer();

    void OnPresent(IDXGISwapChain* pThis, UINT syncInterval, UINT flags);
    void OnResizeBuffers(IDXGISwapChain* pThis, UINT bufferCount, UINT width, UINT height, DXGI_FORMAT newFormat, UINT swapChainFlags);

private:
    bool EnsureInit(IDXGISwapChain* swapChain);
    void ReleaseSwapChainResources();
    void CaptureFrameIfDue(IDXGISwapChain* swapChain);
    void RenderImGui(const igt::ClientSnapshot& snap, const igt::InputActions& acts, float dt);

    igt::Config cfg_;
    std::unique_ptr<igt::TranslateClient> translator_;
    std::unique_ptr<igt::InputController> input_;

    ID3D10Device* device_ = nullptr;
    ID3D10RenderTargetView* rtv_ = nullptr;
    ID3D10Texture2D* staging_tex_ = nullptr;
    uint32_t width_ = 0;
    uint32_t height_ = 0;
    DXGI_FORMAT format_ = DXGI_FORMAT_UNKNOWN;
    HWND hwnd_ = nullptr;
    bool imgui_initialized_ = false;

    igt::GuiMode gui_mode_ = igt::GuiMode::ImGuiFeed;
    bool auto_scan_ = true;
    bool show_source_ = true;
    bool show_overlay_ = true;
    bool interactive_ = false;
    bool pending_manual_scan_ = false;

    std::chrono::steady_clock::time_point last_frame_time_;
    std::chrono::steady_clock::time_point last_scan_time_;

    std::vector<uint8_t> prev_luma_;
    uint32_t prev_luma_w_ = 0;
    uint32_t prev_luma_h_ = 0;
};
