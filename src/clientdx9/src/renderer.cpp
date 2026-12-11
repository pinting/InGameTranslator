#include "renderer.h"
#include "logger.h"

#include "imgui.h"
#include "imgui_impl_dx9.h"
#include "imgui_impl_win32.h"

#include <algorithm>
#include <cstring>

namespace {

inline void SafeRelease(IUnknown* p)
{
    if (p) p->Release();
}

} // namespace

DX9Renderer::DX9Renderer()
{
    cfg_ = igt::LoadConfig();
    igt::InitLogger(cfg_.debug_log, cfg_.log_file);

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

DX9Renderer::~DX9Renderer()
{
    ReleaseResources();
    if (imgui_initialized_)
    {
        ImGui_ImplDX9_Shutdown();
        ImGui_ImplWin32_Shutdown();
        ImGui::DestroyContext();
        imgui_initialized_ = false;
    }
    if (input_) input_->Shutdown();
    if (translator_) translator_->Stop();
}

void DX9Renderer::ReleaseResources()
{
    SafeRelease(sysmem_surface_);
    sysmem_surface_ = nullptr;
}

bool DX9Renderer::EnsureInit(IDirect3DDevice9* pDevice)
{
    if (!pDevice) return false;
    device_ = pDevice;

    if (width_ == 0 || height_ == 0)
    {
        IDirect3DSurface9* backbuffer = nullptr;
        if (SUCCEEDED(pDevice->GetBackBuffer(0, 0, D3DBACKBUFFER_TYPE_MONO, &backbuffer)))
        {
            D3DSURFACE_DESC desc{};
            if (SUCCEEDED(backbuffer->GetDesc(&desc)))
            {
                width_ = desc.Width;
                height_ = desc.Height;
            }
            backbuffer->Release();
        }
        D3DDEVICE_CREATION_PARAMETERS cp{};
        if (SUCCEEDED(pDevice->GetCreationParameters(&cp)))
        {
            hwnd_ = cp.hFocusWindow;
        }
    }

    if (!imgui_initialized_ && hwnd_)
    {
        IMGUI_CHECKVERSION();
        ImGui::CreateContext();
        ImGuiIO& io = ImGui::GetIO();
        io.IniFilename = nullptr;
        ImGui::StyleColorsDark();

        ImGui_ImplWin32_Init(hwnd_);
        if (!ImGui_ImplDX9_Init(pDevice))
        {
            IGT_LOG_ERROR("DX9Renderer: ImGui_ImplDX9_Init failed");
            return false;
        }
        imgui_initialized_ = true;
        IGT_LOG_INFO("DX9Renderer: initialized (%ux%u)", width_, height_);
    }

    return imgui_initialized_;
}

void DX9Renderer::OnReset(IDirect3DDevice9* /*pDevice*/, D3DPRESENT_PARAMETERS* /*pPresentationParameters*/)
{
    ReleaseResources();
    width_ = 0;
    height_ = 0;
    if (imgui_initialized_)
    {
        ImGui_ImplDX9_InvalidateDeviceObjects();
    }
}

void DX9Renderer::CaptureFrameIfDue(IDirect3DDevice9* pDevice)
{
    if (!pDevice || !translator_ || translator_->IsBusy() || width_ == 0 || height_ == 0) return;

    auto now = std::chrono::steady_clock::now();
    bool due = pending_manual_scan_ ||
               (auto_scan_ && std::chrono::duration_cast<std::chrono::milliseconds>(now - last_scan_time_).count() >= cfg_.scan_interval_ms);
    if (!due) return;

    IDirect3DSurface9* backbuffer = nullptr;
    if (FAILED(pDevice->GetBackBuffer(0, 0, D3DBACKBUFFER_TYPE_MONO, &backbuffer))) return;

    if (!sysmem_surface_)
    {
        if (FAILED(pDevice->CreateOffscreenPlainSurface(
                width_, height_, D3DFMT_A8R8G8B8, D3DPOOL_SYSTEMMEM, &sysmem_surface_, nullptr)))
        {
            backbuffer->Release();
            return;
        }
    }

    HRESULT hr = pDevice->GetRenderTargetData(backbuffer, sysmem_surface_);
    backbuffer->Release();
    if (FAILED(hr)) return;

    D3DLOCKED_RECT locked{};
    if (FAILED(sysmem_surface_->LockRect(&locked, nullptr, D3DLOCK_READONLY))) return;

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
    const uint8_t* srcBase = static_cast<const uint8_t*>(locked.pBits);

    for (uint32_t y = 0; y < out_h; ++y)
    {
        uint32_t sy = static_cast<uint32_t>(static_cast<uint64_t>(y) * height_ / out_h);
        const uint8_t* row = srcBase + static_cast<size_t>(sy) * locked.Pitch;
        for (uint32_t x = 0; x < out_w; ++x)
        {
            uint32_t sx = static_cast<uint32_t>(static_cast<uint64_t>(x) * width_ / out_w);
            const uint8_t* px = row + static_cast<size_t>(sx) * 4;
            uint8_t b = px[0];
            uint8_t g = px[1];
            uint8_t r = px[2];
            size_t idx = static_cast<size_t>(y) * out_w + x;
            bgr24[idx * 3 + 0] = b;
            bgr24[idx * 3 + 1] = g;
            bgr24[idx * 3 + 2] = r;
            luma[idx] = static_cast<uint8_t>((77u * r + 150u * g + 29u * b) >> 8);
        }
    }

    sysmem_surface_->UnlockRect();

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

void DX9Renderer::RenderImGui(const igt::ClientSnapshot& snap, const igt::InputActions& acts, float dt)
{
    ImGui_ImplDX9_NewFrame();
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

        if (ImGui::Begin("InGameTranslator DX9", nullptr, ImGuiWindowFlags_NoCollapse))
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

void DX9Renderer::OnEndScene(IDirect3DDevice9* pDevice)
{
    if (!EnsureInit(pDevice)) return;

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

    CaptureFrameIfDue(pDevice);
    igt::ClientSnapshot snap = translator_->GetSnapshot();

    RenderImGui(snap, acts, dt);
    ImGui_ImplDX9_RenderDrawData(ImGui::GetDrawData());
}
