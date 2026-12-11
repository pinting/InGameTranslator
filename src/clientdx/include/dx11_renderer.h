#pragma once

#include "ID3DRenderer.h"
#include "config.h"
#include "imgui_overlay_dx11.h"
#include "input.h"
#include "overlay_renderer_dx11.h"
#include "translate_client.h"

#include <d3d11.h>
#include <chrono>
#include <cstdint>
#include <memory>
#include <vector>

class DX11Renderer : public ID3DRenderer {
public:
    DX11Renderer();
    ~DX11Renderer();

    void OnPresent(IDXGISwapChain* pThis, UINT syncInterval, UINT flags) override;
    void OnResizeBuffers(
        IDXGISwapChain* pThis,
        UINT bufferCount,
        UINT width,
        UINT height,
        DXGI_FORMAT newFormat,
        UINT swapChainFlags) override;

private:
    bool EnsureInit(IDXGISwapChain* swap_chain);
    void ReleaseSwapChainResources();
    void CaptureFrameIfDue(IDXGISwapChain* swap_chain);

    bool initialized_ = false;
    igt::Config cfg_;
    std::unique_ptr<igt::TranslateClient> translator_;
    std::unique_ptr<igt::InputPoller> input_;
    std::unique_ptr<igt::OverlayRendererDX11> overlay_;
    std::unique_ptr<igt::ImGuiOverlayDX11> imgui_;

    ID3D11Device* device_ = nullptr;
    ID3D11DeviceContext* context_ = nullptr;
    ID3D11RenderTargetView* rtv_ = nullptr;
    ID3D11Texture2D* staging_tex_ = nullptr;
    HWND hwnd_ = nullptr;
    uint32_t width_ = 0;
    uint32_t height_ = 0;
    DXGI_FORMAT format_ = DXGI_FORMAT_UNKNOWN;
    bool is_srgb_ = false;

    igt::GuiMode gui_mode_ = igt::GuiMode::ImGuiFeed;
    bool auto_scan_ = true;
    bool show_source_ = true;
    bool interactive_ = false;
    bool show_overlay_ = true;

    std::chrono::steady_clock::time_point last_frame_time_;
    std::chrono::steady_clock::time_point last_scan_time_;
    bool pending_manual_scan_ = false;
    uint64_t frames_skipped_diff_ = 0;
    std::vector<uint8_t> prev_luma_;
    uint32_t prev_luma_w_ = 0;
    uint32_t prev_luma_h_ = 0;
};
