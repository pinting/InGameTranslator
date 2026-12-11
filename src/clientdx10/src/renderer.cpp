#include "renderer.h"
#include "logger.h"

#include "imgui.h"
#include "imgui_impl_dx10.h"
#include "imgui_impl_win32.h"

#include <algorithm>
#include <cstring>

namespace {

inline void SafeRelease(IUnknown* p)
{
    if (p) p->Release();
}

} // namespace

DX10Renderer::DX10Renderer()
{
    cfg_ = igt::LoadConfig();
    if (!cfg_.log_file.empty()) {
        igt::InitLogger(cfg_.debug_log, cfg_.log_file);
    }

    gui_mode_ = cfg_.gui_mode;
    auto_scan_ = cfg_.auto_scan;
    show_source_ = cfg_.show_source_in_feed;

    translator_ = std::make_unique<igt::TranslateClient>(cfg_);
    translator_->Start();

    input_ = std::make_unique<igt::InputController>();
    input_->Init(cfg_);

    auto now = std::chrono::steady_clock::now();
    last_frame_time_ = now;
    last_scan_time_ = now - std::chrono::milliseconds(cfg_.scan_interval_ms);
}

DX10Renderer::~DX10Renderer()
{
    ReleaseSwapChainResources();
    if (imgui_initialized_)
    {
        ImGui_ImplDX10_Shutdown();
        ImGui_ImplWin32_Shutdown();
        ImGui::DestroyContext();
        imgui_initialized_ = false;
    }
    if (input_) input_->Shutdown();
    if (translator_) translator_->Stop();
    SafeRelease(device_);
    device_ = nullptr;
}

void DX10Renderer::ReleaseSwapChainResources()
{
    SafeRelease(staging_tex_);
    staging_tex_ = nullptr;
    SafeRelease(rtv_);
    rtv_ = nullptr;
}

bool DX10Renderer::EnsureInit(IDXGISwapChain* swapChain)
{
    if (!swapChain) return false;

    if (!device_)
    {
        if (FAILED(swapChain->GetDevice(__uuidof(ID3D10Device), reinterpret_cast<void**>(&device_))))
        {
            return false;
        }
    }

    if (!rtv_)
    {
        DXGI_SWAP_CHAIN_DESC sd{};
        if (FAILED(swapChain->GetDesc(&sd))) return false;
        width_ = sd.BufferDesc.Width;
        height_ = sd.BufferDesc.Height;
        format_ = sd.BufferDesc.Format;
        hwnd_ = sd.OutputWindow;

        ID3D10Texture2D* backbuffer = nullptr;
        if (FAILED(swapChain->GetBuffer(0, __uuidof(ID3D10Texture2D), reinterpret_cast<void**>(&backbuffer))))
        {
            return false;
        }
        HRESULT hr = device_->CreateRenderTargetView(backbuffer, nullptr, &rtv_);
        backbuffer->Release();
        if (FAILED(hr)) return false;
    }

    if (!imgui_initialized_ && hwnd_)
    {
        IMGUI_CHECKVERSION();
        ImGui::CreateContext();
        ImGuiIO& io = ImGui::GetIO();
        io.IniFilename = nullptr;
        ImGui::StyleColorsDark();

        ImGui_ImplWin32_Init(hwnd_);
        if (!ImGui_ImplDX10_Init(device_))
        {
            IGT_LOG_ERROR("DX10Renderer: ImGui_ImplDX10_Init failed");
            return false;
        }
        imgui_initialized_ = true;
        IGT_LOG_INFO("DX10Renderer: initialized (%ux%u)", width_, height_);
    }

    return imgui_initialized_;
}

void DX10Renderer::OnResizeBuffers(IDXGISwapChain* /*pThis*/, UINT /*bufferCount*/, UINT /*width*/, UINT /*height*/, DXGI_FORMAT /*newFormat*/, UINT /*swapChainFlags*/)
{
    ReleaseSwapChainResources();
}

void DX10Renderer::CaptureFrameIfDue(IDXGISwapChain* swapChain)
{
    if (!swapChain || !device_ || !translator_ || translator_->IsBusy()) return;

    auto now = std::chrono::steady_clock::now();
    bool due = pending_manual_scan_ ||
               (auto_scan_ && std::chrono::duration_cast<std::chrono::milliseconds>(now - last_scan_time_).count() >= cfg_.scan_interval_ms);
    if (!due) return;

    ID3D10Texture2D* backbuffer = nullptr;
    if (FAILED(swapChain->GetBuffer(0, __uuidof(ID3D10Texture2D), reinterpret_cast<void**>(&backbuffer)))) return;

    if (!staging_tex_)
    {
        D3D10_TEXTURE2D_DESC desc{};
        backbuffer->GetDesc(&desc);
        desc.Usage = D3D10_USAGE_STAGING;
        desc.BindFlags = 0;
        desc.CPUAccessFlags = D3D10_CPU_ACCESS_READ;
        desc.MiscFlags = 0;
        if (FAILED(device_->CreateTexture2D(&desc, nullptr, &staging_tex_)))
        {
            backbuffer->Release();
            return;
        }
    }

    device_->CopyResource(staging_tex_, backbuffer);
    backbuffer->Release();

    D3D10_MAPPED_TEXTURE2D mapped{};
    if (FAILED(staging_tex_->Map(0, D3D10_MAP_READ, 0, &mapped))) return;

    constexpr uint32_t kMaxCaptureWidth = 1280;
    uint32_t out_w = width_;
    uint32_t out_h = height_;
    if (out_w > kMaxCaptureWidth)
    {
        out_h = static_cast<uint32_t>(static_cast<uint64_t>(out_h) * kMaxCaptureWidth / out_w);
        out_w = kMaxCaptureWidth;
    }

    std::vector<uint8_t> bgr24(static_cast<size_t>(out_w) * out_h * 3);
    std::vector<uint8_t> luma(static_cast<size_t>(out_w) * out_h);
    const uint8_t* srcBase = static_cast<const uint8_t*>(mapped.pData);
    const bool is_bgra = (format_ == DXGI_FORMAT_B8G8R8A8_UNORM || format_ == DXGI_FORMAT_B8G8R8A8_UNORM_SRGB);

    for (uint32_t y = 0; y < out_h; ++y)
    {
        uint32_t sy = static_cast<uint32_t>(static_cast<uint64_t>(y) * height_ / out_h);
        const uint8_t* row = srcBase + static_cast<size_t>(sy) * mapped.RowPitch;
        for (uint32_t x = 0; x < out_w; ++x)
        {
            uint32_t sx = static_cast<uint32_t>(static_cast<uint64_t>(x) * width_ / out_w);
            const uint8_t* px = row + static_cast<size_t>(sx) * 4;
            uint8_t r = is_bgra ? px[2] : px[0];
            uint8_t g = px[1];
            uint8_t b = is_bgra ? px[0] : px[2];
            size_t idx = static_cast<size_t>(y) * out_w + x;
            bgr24[idx * 3 + 0] = b;
            bgr24[idx * 3 + 1] = g;
            bgr24[idx * 3 + 2] = r;
            luma[idx] = static_cast<uint8_t>((77u * r + 150u * g + 29u * b) >> 8);
        }
    }

    staging_tex_->Unmap(0);

    if (!pending_manual_scan_ && cfg_.diff_threshold > 0.0)
    {
        if (prev_luma_w_ == out_w && prev_luma_h_ == out_h && prev_luma_.size() == luma.size())
        {
            size_t changed = 0;
            for (size_t i = 0; i < luma.size(); ++i)
            {
                int d = static_cast<int>(luma[i]) - static_cast<int>(prev_luma_[i]);
                if (d < -10 || d > 10) ++changed;
            }
            double diff_pct = (100.0 * static_cast<double>(changed)) / static_cast<double>(luma.size());
            if (diff_pct < cfg_.diff_threshold)
            {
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
    translator_->SubmitRawFrame(
        std::move(bgr24), out_w, out_h,
        static_cast<float>(width_) / static_cast<float>(out_w),
        static_cast<float>(height_) / static_cast<float>(out_h));
}

void DX10Renderer::RenderImGui(const igt::ClientSnapshot& snap, const igt::InputActions& acts, float dt)
{
    ImGui_ImplDX10_NewFrame();
    ImGui_ImplWin32_NewFrame();
    ImGui::NewFrame();

    ImGuiIO& io = ImGui::GetIO();
    io.DeltaTime = std::max(0.0001f, dt);
    if (interactive_ && acts.mouse_valid)
    {
        io.AddMousePosEvent(acts.mouse_x, acts.mouse_y);
        io.AddMouseButtonEvent(0, acts.mouse_left);
    }

    if ((gui_mode_ == igt::GuiMode::Overlay || gui_mode_ == igt::GuiMode::Both) && show_overlay_)
    {
        ImDrawList* bg = ImGui::GetBackgroundDrawList();
        for (const auto& entry : snap.entries)
        {
            const std::string& text = entry.translation.empty() ? entry.message : entry.translation;
            if (text.empty()) continue;
            ImVec2 p0(static_cast<float>(entry.x), static_cast<float>(entry.y));
            ImVec2 p1(p0.x + entry.w, p0.y + entry.h);
            if (cfg_.draw_backdrop)
            {
                bg->AddRectFilled(ImVec2(p0.x - 4.0f, p0.y - 2.0f), ImVec2(p1.x + 4.0f, p1.y + 2.0f), IM_COL32(10, 15, 26, 200), 4.0f);
            }
            bg->AddText(p0, IM_COL32(245, 250, 255, 255), text.c_str());
        }
    }

    if (gui_mode_ == igt::GuiMode::ImGuiFeed || gui_mode_ == igt::GuiMode::Both)
    {
        ImGui::SetNextWindowPos(ImVec2(16.0f, 16.0f), ImGuiCond_FirstUseEver);
        ImGui::SetNextWindowSize(ImVec2(420.0f, 340.0f), ImGuiCond_FirstUseEver);
        ImGui::SetNextWindowBgAlpha(0.84f);

        if (ImGui::Begin("InGameTranslator DX10", nullptr, ImGuiWindowFlags_NoCollapse))
        {
            if (ImGui::Button(auto_scan_ ? "Auto: ON" : "Auto: OFF")) auto_scan_ = !auto_scan_;
            ImGui::SameLine();
            if (ImGui::Button("Scan Now")) pending_manual_scan_ = true;
            ImGui::SameLine();
            if (ImGui::Button("Clear")) { translator_->ClearEntries(); prev_luma_.clear(); }
            ImGui::SameLine();
            if (ImGui::Button(show_source_ ? "Src: ON" : "Src: OFF")) show_source_ = !show_source_;

            ImGui::Separator();
            if (ImGui::BeginChild("FeedScroll", ImVec2(0, 0), false))
            {
                for (const auto& item : snap.feed)
                {
                    if (show_source_ && !item.message.empty())
                    {
                        ImGui::TextColored(ImVec4(0.68f, 0.74f, 0.84f, 1.0f), "%s", item.message.c_str());
                    }
                    if (!item.translation.empty())
                    {
                        ImGui::TextWrapped("%s", item.translation.c_str());
                    }
                    ImGui::Separator();
                }
                if (ImGui::GetScrollY() >= ImGui::GetScrollMaxY() - 20.0f)
                {
                    ImGui::SetScrollHereY(1.0f);
                }
            }
            ImGui::EndChild();
        }
        ImGui::End();
    }

    ImGui::Render();
}

void DX10Renderer::OnPresent(IDXGISwapChain* pThis, UINT /*syncInterval*/, UINT /*flags*/)
{
    static bool first_call = true;
    if (first_call)
    {
        first_call = false;
        IGT_LOG_INFO("DX10 OnPresent first call (swapChain=%p)", static_cast<void*>(pThis));
    }
    if (!EnsureInit(pThis)) return;
    static bool first_init = true;
    if (first_init)
    {
        first_init = false;
        IGT_LOG_INFO("DX10 EnsureInit succeeded");
    }

    auto now = std::chrono::steady_clock::now();
    float dt = std::chrono::duration<float>(now - last_frame_time_).count();
    last_frame_time_ = now;

    igt::InputActions acts = input_->Poll();
    if (acts.trigger_translate)
    {
        if (gui_mode_ == igt::GuiMode::Overlay) pending_manual_scan_ = true;
        else auto_scan_ = !auto_scan_;
    }
    if (acts.trigger_toggle)
    {
        if (gui_mode_ == igt::GuiMode::Overlay) show_overlay_ = !show_overlay_;
        else show_source_ = !show_source_;
    }
    if (acts.trigger_mode)
    {
        gui_mode_ = static_cast<igt::GuiMode>((static_cast<int>(gui_mode_) + 1) % 3);
    }
    if (acts.trigger_interact) interactive_ = !interactive_;
    if (acts.trigger_clear)
    {
        translator_->ClearEntries();
        prev_luma_.clear();
    }

    CaptureFrameIfDue(pThis);
    igt::ClientSnapshot snap = translator_->GetSnapshot();

    RenderImGui(snap, acts, dt);

    device_->OMSetRenderTargets(1, &rtv_, nullptr);
    ImGui_ImplDX10_RenderDrawData(ImGui::GetDrawData());
}
