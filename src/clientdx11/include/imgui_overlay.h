#pragma once

#include "config.h"
#include "input.h"
#include "translate_client.h"

#include <d3d11.h>
#include <windows.h>
#include <cstdint>

struct ImGuiContext;

namespace igt {

struct ImGuiUiActions {
    bool clicked_toggle_auto = false;
    bool clicked_scan_now = false;
    bool clicked_clear = false;
    bool clicked_toggle_source = false;
    bool clicked_cycle_mode = false;
};

struct ImGuiFeedViewState {
    GuiMode gui_mode = GuiMode::ImGuiFeed;
    bool auto_scan = true;
    bool show_source = true;
    bool interactive = false;
    bool is_srgb = false;
    uint32_t screen_w = 800;
    uint32_t screen_h = 600;
    float delta_time = 1.0f / 60.0f;
    uint64_t frames_skipped_diff = 0;
    const ClientSnapshot* snapshot = nullptr;
    const InputActions* input = nullptr;
};

// Dear ImGui live translation feed rendered via DirectX 11.
class ImGuiOverlayDX11 {
public:
    explicit ImGuiOverlayDX11(const Config& cfg);
    ~ImGuiOverlayDX11();

    ImGuiOverlayDX11(const ImGuiOverlayDX11&) = delete;
    ImGuiOverlayDX11& operator=(const ImGuiOverlayDX11&) = delete;

    bool EnsureInitialized(ID3D11Device* device, HWND hwnd, bool is_srgb);
    ImGuiUiActions Render(
        ID3D11DeviceContext* context,
        ID3D11RenderTargetView* rtv,
        const ImGuiFeedViewState& state);
    void Shutdown();

private:
    void ApplyTheme(bool is_srgb);
    void LoadFonts();
    bool CreateDeviceObjects();
    bool CreateFontsTexture();
    void RenderDrawData(ID3D11DeviceContext* context, ID3D11RenderTargetView* rtv);

    Config cfg_;
    ImGuiContext* ctx_ = nullptr;
    ID3D11Device* device_ = nullptr;
    HWND hwnd_ = nullptr;
    bool initialized_ = false;
    bool applied_srgb_theme_ = false;
    uint64_t last_seen_feed_rev_ = 0;

    ID3D11VertexShader* vs_ = nullptr;
    ID3D11PixelShader* ps_ = nullptr;
    ID3D11InputLayout* input_layout_ = nullptr;
    ID3D11Buffer* cb_ = nullptr;
    ID3D11BlendState* blend_state_ = nullptr;
    ID3D11RasterizerState* rast_state_ = nullptr;
    ID3D11DepthStencilState* ds_state_ = nullptr;
    ID3D11SamplerState* sampler_ = nullptr;
    ID3D11ShaderResourceView* font_srv_ = nullptr;
    ID3D11Buffer* vb_ = nullptr;
    ID3D11Buffer* ib_ = nullptr;
    int vb_size_ = 0;
    int ib_size_ = 0;
};

} // namespace igt
