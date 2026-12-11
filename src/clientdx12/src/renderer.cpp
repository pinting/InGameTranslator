#include "renderer.h"
#include "logger.h"

#include "imgui.h"
#include "imgui_impl_dx12.h"
#include "imgui_impl_win32.h"

#include <algorithm>
#include <cstring>

namespace {

inline void SafeRelease(IUnknown* p)
{
    if (p) p->Release();
}

} // namespace

DX12Renderer::DX12Renderer()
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

DX12Renderer::~DX12Renderer()
{
    WaitForGpu();
    ReleaseSwapChainResources();
    if (imgui_initialized_)
    {
        ImGui_ImplDX12_Shutdown();
        ImGui_ImplWin32_Shutdown();
        ImGui::DestroyContext();
        imgui_initialized_ = false;
    }
    if (input_) input_->Shutdown();
    if (translator_) translator_->Stop();
    if (fence_event_)
    {
        CloseHandle(fence_event_);
        fence_event_ = nullptr;
    }
    SafeRelease(fence_); fence_ = nullptr;
    SafeRelease(cmd_list_); cmd_list_ = nullptr;
    SafeRelease(srv_heap_); srv_heap_ = nullptr;
    SafeRelease(rtv_heap_); rtv_heap_ = nullptr;
    SafeRelease(device_); device_ = nullptr;
}

void DX12Renderer::SetCommandQueue(ID3D12CommandQueue* commandQueue)
{
    if (!command_queue_ && commandQueue)
    {
        command_queue_ = commandQueue;
    }
}

void DX12Renderer::WaitForGpu()
{
    if (!command_queue_ || !fence_ || !fence_event_) return;
    ++fence_value_;
    if (SUCCEEDED(command_queue_->Signal(fence_, fence_value_)))
    {
        if (fence_->GetCompletedValue() < fence_value_)
        {
            fence_->SetEventOnCompletion(fence_value_, fence_event_);
            WaitForSingleObject(fence_event_, 2000);
        }
    }
}

void DX12Renderer::ReleaseSwapChainResources()
{
    for (auto& f : frames_)
    {
        SafeRelease(f.backbuffer);
        SafeRelease(f.command_allocator);
    }
    frames_.clear();
    SafeRelease(readback_buffer_);
    readback_buffer_ = nullptr;
    readback_size_ = 0;
}

bool DX12Renderer::EnsureInit(IDXGISwapChain* swapChain)
{
    if (!swapChain || !command_queue_) return false;

    if (!device_)
    {
        if (FAILED(swapChain->GetDevice(IID_PPV_ARGS(&device_))))
        {
            return false;
        }
        if (FAILED(device_->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence_))))
        {
            return false;
        }
        fence_event_ = CreateEventW(nullptr, FALSE, FALSE, nullptr);

        D3D12_DESCRIPTOR_HEAP_DESC srvDesc{};
        srvDesc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
        srvDesc.NumDescriptors = 1;
        srvDesc.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
        if (FAILED(device_->CreateDescriptorHeap(&srvDesc, IID_PPV_ARGS(&srv_heap_))))
        {
            return false;
        }
    }

    if (frames_.empty())
    {
        DXGI_SWAP_CHAIN_DESC scDesc{};
        if (FAILED(swapChain->GetDesc(&scDesc))) return false;

        width_ = scDesc.BufferDesc.Width;
        height_ = scDesc.BufferDesc.Height;
        format_ = scDesc.BufferDesc.Format;
        hwnd_ = scDesc.OutputWindow;

        uint32_t bufferCount = scDesc.BufferCount;
        if (bufferCount == 0) return false;

        if (!rtv_heap_)
        {
            D3D12_DESCRIPTOR_HEAP_DESC rtvDesc{};
            rtvDesc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_RTV;
            rtvDesc.NumDescriptors = bufferCount;
            rtvDesc.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_NONE;
            if (FAILED(device_->CreateDescriptorHeap(&rtvDesc, IID_PPV_ARGS(&rtv_heap_))))
            {
                return false;
            }
        }

        UINT rtvStep = device_->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_RTV);
        D3D12_CPU_DESCRIPTOR_HANDLE rtvStart = rtv_heap_->GetCPUDescriptorHandleForHeapStart();

        frames_.resize(bufferCount);
        for (uint32_t i = 0; i < bufferCount; ++i)
        {
            if (FAILED(device_->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&frames_[i].command_allocator))))
            {
                ReleaseSwapChainResources();
                return false;
            }
            if (FAILED(swapChain->GetBuffer(i, IID_PPV_ARGS(&frames_[i].backbuffer))))
            {
                ReleaseSwapChainResources();
                return false;
            }
            frames_[i].rtv_handle.ptr = rtvStart.ptr + static_cast<SIZE_T>(i) * rtvStep;
            device_->CreateRenderTargetView(frames_[i].backbuffer, nullptr, frames_[i].rtv_handle);
        }

        if (!cmd_list_)
        {
            if (FAILED(device_->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT,
                                                  frames_[0].command_allocator, nullptr, IID_PPV_ARGS(&cmd_list_))))
            {
                ReleaseSwapChainResources();
                return false;
            }
            cmd_list_->Close();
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

        ImGui_ImplDX12_InitInfo init_info{};
        init_info.Device = device_;
        init_info.CommandQueue = command_queue_;
        init_info.NumFramesInFlight = static_cast<int>(frames_.size());
        init_info.RTVFormat = format_;
        init_info.DSVFormat = DXGI_FORMAT_UNKNOWN;
        init_info.SrvDescriptorHeap = srv_heap_;
        init_info.LegacySingleSrvCpuDescriptor = srv_heap_->GetCPUDescriptorHandleForHeapStart();
        init_info.LegacySingleSrvGpuDescriptor = srv_heap_->GetGPUDescriptorHandleForHeapStart();

        if (!ImGui_ImplDX12_Init(&init_info))
        {
            IGT_LOG_ERROR("DX12Renderer: ImGui_ImplDX12_Init failed");
            return false;
        }
        imgui_initialized_ = true;
        IGT_LOG_INFO("DX12Renderer: initialized (%ux%u, buffers=%zu)", width_, height_, frames_.size());
    }

    return imgui_initialized_;
}

void DX12Renderer::OnResizeBuffers(IDXGISwapChain* /*pThis*/, UINT /*bufferCount*/, UINT /*width*/, UINT /*height*/, DXGI_FORMAT /*newFormat*/, UINT /*swapChainFlags*/)
{
    WaitForGpu();
    ReleaseSwapChainResources();
    SafeRelease(rtv_heap_);
    rtv_heap_ = nullptr;
}

void DX12Renderer::CaptureFrameIfDue(IDXGISwapChain3* swapChain3, uint32_t bufferIndex)
{
    if (!swapChain3 || bufferIndex >= frames_.size() || !translator_) return;
    if (translator_->IsBusy()) return;

    auto now = std::chrono::steady_clock::now();
    bool due = pending_manual_scan_ ||
               (auto_scan_ && std::chrono::duration_cast<std::chrono::milliseconds>(now - last_scan_time_).count() >= cfg_.scan_interval_ms);
    if (!due) return;

    ID3D12Resource* backbuffer = frames_[bufferIndex].backbuffer;
    if (!backbuffer) return;

    D3D12_RESOURCE_DESC desc = backbuffer->GetDesc();
    D3D12_PLACED_SUBRESOURCE_FOOTPRINT footprint{};
    UINT numRows = 0;
    UINT64 rowSizeInBytes = 0;
    UINT64 totalBytes = 0;
    device_->GetCopyableFootprints(&desc, 0, 1, 0, &footprint, &numRows, &rowSizeInBytes, &totalBytes);

    if (!readback_buffer_ || readback_size_ < totalBytes)
    {
        SafeRelease(readback_buffer_);
        D3D12_HEAP_PROPERTIES heapProps{};
        heapProps.Type = D3D12_HEAP_TYPE_READBACK;

        D3D12_RESOURCE_DESC bufDesc{};
        bufDesc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
        bufDesc.Width = totalBytes;
        bufDesc.Height = 1;
        bufDesc.DepthOrArraySize = 1;
        bufDesc.MipLevels = 1;
        bufDesc.SampleDesc.Count = 1;
        bufDesc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;

        if (FAILED(device_->CreateCommittedResource(&heapProps, D3D12_HEAP_FLAG_NONE, &bufDesc,
                                                    D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&readback_buffer_))))
        {
            return;
        }
        readback_size_ = totalBytes;
    }

    FrameContext& fc = frames_[bufferIndex];
    fc.command_allocator->Reset();
    cmd_list_->Reset(fc.command_allocator, nullptr);

    D3D12_RESOURCE_BARRIER barrier{};
    barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    barrier.Transition.pResource = backbuffer;
    barrier.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
    barrier.Transition.StateBefore = D3D12_RESOURCE_STATE_PRESENT;
    barrier.Transition.StateAfter = D3D12_RESOURCE_STATE_COPY_SOURCE;
    cmd_list_->ResourceBarrier(1, &barrier);

    D3D12_TEXTURE_COPY_LOCATION srcLoc{};
    srcLoc.pResource = backbuffer;
    srcLoc.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
    srcLoc.SubresourceIndex = 0;

    D3D12_TEXTURE_COPY_LOCATION dstLoc{};
    dstLoc.pResource = readback_buffer_;
    dstLoc.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
    dstLoc.PlacedFootprint = footprint;

    cmd_list_->CopyTextureRegion(&dstLoc, 0, 0, 0, &srcLoc, nullptr);

    std::swap(barrier.Transition.StateBefore, barrier.Transition.StateAfter);
    cmd_list_->ResourceBarrier(1, &barrier);
    cmd_list_->Close();

    ID3D12CommandList* lists[] = { cmd_list_ };
    command_queue_->ExecuteCommandLists(1, lists);
    WaitForGpu();

    void* mapped = nullptr;
    D3D12_RANGE readRange{ 0, static_cast<SIZE_T>(totalBytes) };
    if (FAILED(readback_buffer_->Map(0, &readRange, &mapped))) return;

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
    const uint8_t* srcBase = static_cast<const uint8_t*>(mapped) + footprint.Offset;
    const bool is_bgra = (format_ == DXGI_FORMAT_B8G8R8A8_UNORM || format_ == DXGI_FORMAT_B8G8R8A8_UNORM_SRGB);

    for (uint32_t y = 0; y < out_h; ++y)
    {
        uint32_t sy = static_cast<uint32_t>(static_cast<uint64_t>(y) * height_ / out_h);
        const uint8_t* row = srcBase + static_cast<size_t>(sy) * footprint.Footprint.RowPitch;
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

    D3D12_RANGE emptyRange{ 0, 0 };
    readback_buffer_->Unmap(0, &emptyRange);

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
    translator_->SubmitRawFrame(
        std::move(bgr24), out_w, out_h,
        static_cast<float>(width_) / static_cast<float>(out_w),
        static_cast<float>(height_) / static_cast<float>(out_h));
}

void DX12Renderer::RenderImGui(const igt::ClientSnapshot& snap, const igt::InputActions& acts, float dt)
{
    ImGui_ImplDX12_NewFrame();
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

        if (ImGui::Begin("InGameTranslator DX12", nullptr, ImGuiWindowFlags_NoCollapse))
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

void DX12Renderer::OnPresent(IDXGISwapChain* pThis, UINT /*syncInterval*/, UINT /*flags*/)
{
    if (!EnsureInit(pThis)) return;

    IDXGISwapChain3* sc3 = nullptr;
    if (FAILED(pThis->QueryInterface(IID_PPV_ARGS(&sc3)))) return;
    uint32_t bufferIndex = sc3->GetCurrentBackBufferIndex();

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

    CaptureFrameIfDue(sc3, bufferIndex);
    igt::ClientSnapshot snap = translator_->GetSnapshot();

    RenderImGui(snap, acts, dt);

    FrameContext& fc = frames_[bufferIndex];
    fc.command_allocator->Reset();
    cmd_list_->Reset(fc.command_allocator, nullptr);

    D3D12_RESOURCE_BARRIER barrier{};
    barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    barrier.Transition.pResource = fc.backbuffer;
    barrier.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
    barrier.Transition.StateBefore = D3D12_RESOURCE_STATE_PRESENT;
    barrier.Transition.StateAfter = D3D12_RESOURCE_STATE_RENDER_TARGET;
    cmd_list_->ResourceBarrier(1, &barrier);

    cmd_list_->OMSetRenderTargets(1, &fc.rtv_handle, FALSE, nullptr);
    ID3D12DescriptorHeap* heaps[] = { srv_heap_ };
    cmd_list_->SetDescriptorHeaps(1, heaps);
    ImGui_ImplDX12_RenderDrawData(ImGui::GetDrawData(), cmd_list_);

    std::swap(barrier.Transition.StateBefore, barrier.Transition.StateAfter);
    cmd_list_->ResourceBarrier(1, &barrier);
    cmd_list_->Close();

    ID3D12CommandList* lists[] = { cmd_list_ };
    command_queue_->ExecuteCommandLists(1, lists);
    WaitForGpu();

    sc3->Release();
}
