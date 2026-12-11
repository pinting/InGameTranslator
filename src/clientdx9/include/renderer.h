#pragma once

#include "config.h"
#include "input.h"
#include "translate_client.h"

#include <d3d9.h>
#include <chrono>
#include <cstdint>
#include <memory>
#include <vector>

class DX9Renderer
{
public:
    DX9Renderer();
    ~DX9Renderer();

    void OnEndScene(IDirect3DDevice9* pDevice);
    void OnReset(IDirect3DDevice9* pDevice, D3DPRESENT_PARAMETERS* pPresentationParameters);

private:
    bool EnsureInit(IDirect3DDevice9* pDevice);
    void ReleaseResources();
    void CaptureFrameIfDue(IDirect3DDevice9* pDevice);
    void RenderImGui(const igt::ClientSnapshot& snap, const igt::InputActions& acts, float dt);

    igt::Config cfg_;
    std::unique_ptr<igt::TranslateClient> translator_;
    std::unique_ptr<igt::InputController> input_;

    IDirect3DDevice9* device_ = nullptr;
    IDirect3DSurface9* sysmem_surface_ = nullptr;
    uint32_t width_ = 0;
    uint32_t height_ = 0;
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
