#include "renderer.h"
#include "image_encoder.h"
#include "logger.h"

#include <algorithm>
#include <cstring>

namespace {

bool IsSrgbFormat(DXGI_FORMAT fmt) {
    return fmt == DXGI_FORMAT_R8G8B8A8_UNORM_SRGB ||
           fmt == DXGI_FORMAT_B8G8R8A8_UNORM_SRGB;
}

bool IsBgraFormat(DXGI_FORMAT fmt) {
    return fmt == DXGI_FORMAT_B8G8R8A8_UNORM ||
           fmt == DXGI_FORMAT_B8G8R8A8_UNORM_SRGB;
}

} // namespace

DX11Renderer::DX11Renderer() {
    cfg_ = igt::LoadConfig();
    igt::InitLogger(cfg_.debug_log, cfg_.log_file);

    gui_mode_ = cfg_.gui_mode;
    auto_scan_ = cfg_.auto_scan;
    show_source_ = cfg_.show_source_in_feed;

    translator_ = std::make_unique<igt::TranslateClient>(cfg_);
    translator_->Start();

    input_ = std::make_unique<igt::InputController>();
    input_->Init(cfg_);

    overlay_ = std::make_unique<igt::OverlayRendererDX11>(cfg_);
    imgui_ = std::make_unique<igt::ImGuiOverlayDX11>(cfg_);

    auto now = std::chrono::steady_clock::now();
    last_frame_time_ = now;
    last_scan_time_ = now - std::chrono::milliseconds(cfg_.scan_interval_ms);
}

DX11Renderer::~DX11Renderer() {
    ReleaseSwapChainResources();
    if (imgui_) imgui_->Shutdown();
    if (overlay_) overlay_->Shutdown();
    if (input_) input_->Shutdown();
    if (translator_) translator_->Stop();
    if (context_) { context_->Release(); context_ = nullptr; }
    if (device_) { device_->Release(); device_ = nullptr; }
}

void DX11Renderer::ReleaseSwapChainResources() {
    if (staging_tex_) { staging_tex_->Release(); staging_tex_ = nullptr; }
    if (rtv_) { rtv_->Release(); rtv_ = nullptr; }
    width_ = 0;
    height_ = 0;
}

bool DX11Renderer::EnsureInit(IDXGISwapChain* swap_chain) {
    if (!swap_chain) return false;

    if (!device_) {
        if (FAILED(swap_chain->GetDevice(__uuidof(ID3D11Device), reinterpret_cast<void**>(&device_)))) {
            return false;
        }
        device_->GetImmediateContext(&context_);
        if (!context_) return false;
        overlay_->Initialize(device_, context_);
    }

    if (!rtv_) {
        DXGI_SWAP_CHAIN_DESC sd{};
        if (FAILED(swap_chain->GetDesc(&sd))) return false;

        hwnd_ = sd.OutputWindow;
        width_ = sd.BufferDesc.Width;
        height_ = sd.BufferDesc.Height;
        format_ = sd.BufferDesc.Format;
        is_srgb_ = IsSrgbFormat(format_);

        ID3D11Texture2D* back_buffer = nullptr;
        if (FAILED(swap_chain->GetBuffer(0, __uuidof(ID3D11Texture2D), reinterpret_cast<void**>(&back_buffer)))) {
            return false;
        }
        HRESULT hr = device_->CreateRenderTargetView(back_buffer, nullptr, &rtv_);
        back_buffer->Release();
        if (FAILED(hr) || !rtv_) return false;

        imgui_->EnsureInitialized(device_, hwnd_, is_srgb_);
    }

    initialized_ = true;
    return true;
}

void DX11Renderer::OnResizeBuffers(
    IDXGISwapChain* /*pThis*/,
    UINT /*bufferCount*/,
    UINT /*width*/,
    UINT /*height*/,
    DXGI_FORMAT /*newFormat*/,
    UINT /*swapChainFlags*/) {
    ReleaseSwapChainResources();
}

void DX11Renderer::CaptureFrameIfDue(IDXGISwapChain* swap_chain) {
    if (!translator_ || !device_ || !context_ || width_ == 0 || height_ == 0) return;

    auto now = std::chrono::steady_clock::now();
    bool due = pending_manual_scan_;
    if (!due && auto_scan_) {
        auto elapsed_ms = std::chrono::duration_cast<std::chrono::milliseconds>(now - last_scan_time_).count();
        if (elapsed_ms >= cfg_.scan_interval_ms) {
            due = true;
        }
    }
    if (!due || translator_->IsBusy()) return;

    if (!staging_tex_) {
        D3D11_TEXTURE2D_DESC td{};
        td.Width = width_;
        td.Height = height_;
        td.MipLevels = 1;
        td.ArraySize = 1;
        td.Format = format_;
        td.SampleDesc.Count = 1;
        td.Usage = D3D11_USAGE_STAGING;
        td.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        if (FAILED(device_->CreateTexture2D(&td, nullptr, &staging_tex_))) {
            return;
        }
    }

    ID3D11Texture2D* back_buffer = nullptr;
    if (FAILED(swap_chain->GetBuffer(0, __uuidof(ID3D11Texture2D), reinterpret_cast<void**>(&back_buffer)))) {
        return;
    }
    context_->CopyResource(staging_tex_, back_buffer);
    back_buffer->Release();

    D3D11_MAPPED_SUBRESOURCE mapped{};
    if (FAILED(context_->Map(staging_tex_, 0, D3D11_MAP_READ, 0, &mapped))) {
        return;
    }

    uint32_t out_w = width_;
    uint32_t out_h = height_;
    if (cfg_.max_capture_width > 0 && out_w > cfg_.max_capture_width) {
        out_h = static_cast<uint32_t>(
            (static_cast<uint64_t>(height_) * cfg_.max_capture_width) / width_);
        out_w = cfg_.max_capture_width;
        if (out_h == 0) out_h = 1;
    }

    const bool is_bgra = IsBgraFormat(format_);
    std::vector<uint8_t> rgba(static_cast<size_t>(out_w) * out_h * 4);
    const uint8_t* src = static_cast<const uint8_t*>(mapped.pData);

    for (uint32_t y = 0; y < out_h; ++y) {
        uint32_t sy = (out_h == height_) ? y : (y * height_) / out_h;
        const uint8_t* row = src + static_cast<size_t>(sy) * mapped.RowPitch;
        uint8_t* dst = rgba.data() + static_cast<size_t>(y) * out_w * 4;
        for (uint32_t x = 0; x < out_w; ++x) {
            uint32_t sx = (out_w == width_) ? x : (x * width_) / out_w;
            const uint8_t* px = row + static_cast<size_t>(sx) * 4;
            if (is_bgra) {
                dst[x * 4 + 0] = px[2];
                dst[x * 4 + 1] = px[1];
                dst[x * 4 + 2] = px[0];
                dst[x * 4 + 3] = px[3];
            } else {
                dst[x * 4 + 0] = px[0];
                dst[x * 4 + 1] = px[1];
                dst[x * 4 + 2] = px[2];
                dst[x * 4 + 3] = px[3];
            }
        }
    }
    context_->Unmap(staging_tex_, 0);

    if (!pending_manual_scan_ && cfg_.diff_threshold > 0.0f) {
        std::vector<uint8_t> luma(static_cast<size_t>(out_w) * out_h);
        for (size_t i = 0; i < luma.size(); ++i) {
            luma[i] = static_cast<uint8_t>(
                (77u * rgba[i * 4 + 0] + 150u * rgba[i * 4 + 1] + 29u * rgba[i * 4 + 2]) >> 8);
        }
        if (prev_luma_w_ == out_w && prev_luma_h_ == out_h && prev_luma_.size() == luma.size()) {
            size_t changed = 0;
            for (size_t i = 0; i < luma.size(); ++i) {
                int d = static_cast<int>(luma[i]) - static_cast<int>(prev_luma_[i]);
                if (d < -10 || d > 10) ++changed;
            }
            double diff_pct = (100.0 * static_cast<double>(changed)) / static_cast<double>(luma.size());
            if (diff_pct < cfg_.diff_threshold) {
                ++frames_skipped_diff_;
                last_scan_time_ = now;
                return;
            }
        }
        prev_luma_ = std::move(luma);
        prev_luma_w_ = out_w;
        prev_luma_h_ = out_h;
    }

    pending_manual_scan_ = false;
    last_scan_time_ = now;
    std::vector<uint8_t> bgr24(static_cast<size_t>(out_w) * out_h * 3);
    for (size_t i = 0, n = static_cast<size_t>(out_w) * out_h; i < n; ++i) {
        bgr24[i * 3 + 0] = rgba[i * 4 + 2];
        bgr24[i * 3 + 1] = rgba[i * 4 + 1];
        bgr24[i * 3 + 2] = rgba[i * 4 + 0];
    }
    translator_->SubmitRawFrame(
        std::move(bgr24), out_w, out_h,
        static_cast<float>(width_) / static_cast<float>(out_w),
        static_cast<float>(height_) / static_cast<float>(out_h));
}

void DX11Renderer::OnPresent(IDXGISwapChain* pThis, UINT /*syncInterval*/, UINT /*flags*/) {
    if (!EnsureInit(pThis)) return;

    auto now = std::chrono::steady_clock::now();
    float dt = std::chrono::duration<float>(now - last_frame_time_).count();
    last_frame_time_ = now;

    igt::InputActions acts = input_->Poll();
    if (acts.trigger_translate) {
        if (gui_mode_ == igt::GuiMode::Overlay) {
            pending_manual_scan_ = true;
        } else {
            auto_scan_ = !auto_scan_;
        }
    }
    if (acts.trigger_toggle) {
        if (gui_mode_ == igt::GuiMode::Overlay) {
            show_overlay_ = !show_overlay_;
        } else {
            show_source_ = !show_source_;
        }
    }
    if (acts.trigger_mode) {
        gui_mode_ = static_cast<igt::GuiMode>((static_cast<int>(gui_mode_) + 1) % 3);
    }
    if (acts.trigger_interact) {
        interactive_ = !interactive_;
    }
    if (acts.trigger_clear) {
        translator_->ClearEntries();
        prev_luma_.clear();
    }

    CaptureFrameIfDue(pThis);

    igt::ClientSnapshot snap = translator_->GetSnapshot();

    if (gui_mode_ == igt::GuiMode::Overlay || gui_mode_ == igt::GuiMode::Both) {
        overlay_->Render(context_, rtv_, width_, height_, snap, show_overlay_);
    }

    if (gui_mode_ == igt::GuiMode::ImGuiFeed || gui_mode_ == igt::GuiMode::Both) {
        igt::ImGuiFeedViewState state{};
        state.gui_mode = gui_mode_;
        state.auto_scan = auto_scan_;
        state.show_source = show_source_;
        state.interactive = interactive_;
        state.is_srgb = is_srgb_;
        state.screen_w = width_;
        state.screen_h = height_;
        state.delta_time = dt;
        state.frames_skipped_diff = frames_skipped_diff_;
        state.snapshot = &snap;
        state.input = &acts;

        igt::ImGuiUiActions ui = imgui_->Render(context_, rtv_, state);
        if (ui.clicked_toggle_auto) auto_scan_ = !auto_scan_;
        if (ui.clicked_scan_now) pending_manual_scan_ = true;
        if (ui.clicked_clear) {
            translator_->ClearEntries();
            prev_luma_.clear();
        }
        if (ui.clicked_toggle_source) show_source_ = !show_source_;
        if (ui.clicked_cycle_mode) {
            gui_mode_ = static_cast<igt::GuiMode>((static_cast<int>(gui_mode_) + 1) % 3);
        }
    }
}
