// D3D12 overlay renderer: records into its own command list on the game's presenting queue
// (the queue a D3D12 swapchain reports from GetDevice), right before the real Present.
// Captures go to a readback buffer and are harvested once their fence value has completed.

#include "renderers/renderers.h"

#include "logger.h"

#include "imgui.h"

#include <algorithm>
#include <utility>
#include <vector>

namespace igt::dx {

namespace {

constexpr DWORD kFenceTimeoutMs = 2000;

D3D12_RESOURCE_BARRIER Transition(ID3D12Resource* resource, D3D12_RESOURCE_STATES from, D3D12_RESOURCE_STATES to) {
    D3D12_RESOURCE_BARRIER b{};
    b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    b.Transition.pResource = resource;
    b.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
    b.Transition.StateBefore = from;
    b.Transition.StateAfter = to;
    return b;
}

class Dx12Renderer final : public DxgiRenderer {
public:
    explicit Dx12Renderer(ID3D12CommandQueue* queue) : queue_(queue) {
        ready_ = queue_->GetDesc().Type == D3D12_COMMAND_LIST_TYPE_DIRECT &&
                 SUCCEEDED(queue_->GetDevice(IID_PPV_ARGS(&device_))) &&
                 SUCCEEDED(device_->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence_))) &&
                 (event_ = CreateEventW(nullptr, FALSE, FALSE, nullptr)) != nullptr;
        if (ready_) {
            D3D12_DESCRIPTOR_HEAP_DESC srv{D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, 1,
                                           D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE, 0};
            D3D12_DESCRIPTOR_HEAP_DESC rtv{D3D12_DESCRIPTOR_HEAP_TYPE_RTV, 1, D3D12_DESCRIPTOR_HEAP_FLAG_NONE, 0};
            ready_ = SUCCEEDED(device_->CreateDescriptorHeap(&srv, IID_PPV_ARGS(&srv_heap_))) &&
                     SUCCEEDED(device_->CreateDescriptorHeap(&rtv, IID_PPV_ARGS(&rtv_heap_)));
        }
        IGT_LOG_INFO("D3D12 overlay renderer %s", ready_ ? "created" : "unavailable (not a direct queue?)");
    }

    ~Dx12Renderer() override {
        WaitIdle();
        ShutdownImGui();
        if (event_) CloseHandle(event_);
    }

    void ReleaseBackBuffers() override {
        WaitIdle(); // our command lists may still reference the old buffers
        pending_ = CaptureKind::None;
    }

    void Present(IDXGISwapChain* sc) override {
        ComPtr<IDXGISwapChain3> sc3;
        DXGI_SWAP_CHAIN_DESC desc{};
        if (!ready_ || FAILED(sc->QueryInterface(IID_PPV_ARGS(&sc3))) || FAILED(sc->GetDesc(&desc))) return;
        const UINT index = sc3->GetCurrentBackBufferIndex();
        ComPtr<ID3D12Resource> back;
        if (FAILED(sc->GetBuffer(index, IID_PPV_ARGS(&back)))) return;
        const D3D12_RESOURCE_DESC rd = back->GetDesc();
        const DXGI_FORMAT format = TypedFormat(rd.Format);
        if (!EnsureFrames(desc.BufferCount, format)) return;
        Frame& frame = frames_[index % frames_.size()];

        // This slot's allocator may still be executing from the previous round.
        if (!WaitFor(frame.fence_value)) return;
        if (pending_ != CaptureKind::None && fence_->GetCompletedValue() >= pending_value_) HarvestCapture();

        Overlay& overlay = SharedOverlay();
        const FrameDecision decision = overlay.BeginFrame(SurfaceOf(desc, format));
        const bool can_copy = pending_ == CaptureKind::None && PixelFormatOf(format);
        const bool capture = decision.capture && can_copy && EnsureReadback(rd);
        overlay.MakeCurrent();
        ImGui_ImplDX12_NewFrame();
        ImDrawData* dd = overlay.Render();
        const bool dump = dd && !capture && can_copy && TakeOverlayDumpTicket() && EnsureReadback(rd);
        if (!capture && !dd) return;

        frame.allocator->Reset();
        list_->Reset(frame.allocator.Get(), nullptr);
        D3D12_RESOURCE_STATES state = D3D12_RESOURCE_STATE_PRESENT;
        auto to = [&](D3D12_RESOURCE_STATES next) {
            const D3D12_RESOURCE_BARRIER b = Transition(back.Get(), state, next);
            list_->ResourceBarrier(1, &b);
            state = next;
        };

        auto copy_to_readback = [&] {
            to(D3D12_RESOURCE_STATE_COPY_SOURCE);
            D3D12_TEXTURE_COPY_LOCATION src{back.Get(), D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX, {}};
            src.SubresourceIndex = 0;
            D3D12_TEXTURE_COPY_LOCATION dst{readback_.Get(), D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT, {}};
            dst.PlacedFootprint = footprint_;
            list_->CopyTextureRegion(&dst, 0, 0, 0, &src, nullptr);
        };

        if (capture) copy_to_readback(); // before drawing, so the overlay is not fed back into OCR
        if (dd) {
            to(D3D12_RESOURCE_STATE_RENDER_TARGET);
            const D3D12_CPU_DESCRIPTOR_HANDLE rtv = rtv_heap_->GetCPUDescriptorHandleForHeapStart();
            D3D12_RENDER_TARGET_VIEW_DESC view{};
            view.Format = format;
            view.ViewDimension = D3D12_RTV_DIMENSION_TEXTURE2D;
            device_->CreateRenderTargetView(back.Get(), &view, rtv);
            list_->OMSetRenderTargets(1, &rtv, FALSE, nullptr);
            ID3D12DescriptorHeap* heaps[] = {srv_heap_.Get()};
            list_->SetDescriptorHeaps(1, heaps);
            ImGui_ImplDX12_RenderDrawData(dd, list_.Get());
        }
        if (dump) copy_to_readback();
        to(D3D12_RESOURCE_STATE_PRESENT);
        list_->Close();

        ID3D12CommandList* lists[] = {list_.Get()};
        queue_->ExecuteCommandLists(1, lists);
        frame.fence_value = ++fence_counter_;
        queue_->Signal(fence_.Get(), frame.fence_value);
        if (capture || dump) {
            pending_ = capture ? CaptureKind::Ocr : CaptureKind::OverlayDump;
            pending_forced_ = decision.forced;
            pending_value_ = frame.fence_value;
        }
    }

private:
    struct Frame {
        ComPtr<ID3D12CommandAllocator> allocator;
        UINT64 fence_value = 0;
    };

    bool EnsureFrames(UINT count, DXGI_FORMAT format) {
        count = std::max(count, 2u);
        if (frames_.size() != count) {
            WaitIdle();
            frames_.assign(count, {});
            for (Frame& f : frames_) {
                if (FAILED(device_->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT,
                                                           IID_PPV_ARGS(&f.allocator)))) {
                    frames_.clear();
                    return false;
                }
            }
            if (!list_ && FAILED(device_->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT,
                                                            frames_[0].allocator.Get(), nullptr,
                                                            IID_PPV_ARGS(&list_)))) {
                return false;
            }
            if (list_) list_->Close();
            ShutdownImGui(); // NumFramesInFlight changed
        }
        if (imgui_ready_ && imgui_format_ == format) return true;
        ShutdownImGui();

        ImGui_ImplDX12_InitInfo info;
        info.Device = device_.Get();
        info.CommandQueue = queue_.Get();
        info.NumFramesInFlight = static_cast<int>(frames_.size());
        info.RTVFormat = format;
        info.DSVFormat = DXGI_FORMAT_UNKNOWN;
        info.UserData = this;
        info.SrvDescriptorHeap = srv_heap_.Get();
        info.SrvDescriptorAllocFn = [](ImGui_ImplDX12_InitInfo* i, D3D12_CPU_DESCRIPTOR_HANDLE* cpu,
                                       D3D12_GPU_DESCRIPTOR_HANDLE* gpu) {
            *cpu = i->SrvDescriptorHeap->GetCPUDescriptorHandleForHeapStart(); // the font atlas only
            *gpu = i->SrvDescriptorHeap->GetGPUDescriptorHandleForHeapStart();
        };
        info.SrvDescriptorFreeFn = [](ImGui_ImplDX12_InitInfo*, D3D12_CPU_DESCRIPTOR_HANDLE,
                                      D3D12_GPU_DESCRIPTOR_HANDLE) {};
        SharedOverlay().MakeCurrent();
        imgui_ready_ = ImGui_ImplDX12_Init(&info);
        imgui_format_ = format;
        if (!imgui_ready_) IGT_LOG_ERROR("ImGui_ImplDX12_Init failed (format %d)", static_cast<int>(format));
        return imgui_ready_;
    }

    void ShutdownImGui() {
        if (!imgui_ready_) return;
        WaitIdle();
        SharedOverlay().MakeCurrent();
        ImGui_ImplDX12_Shutdown();
        imgui_ready_ = false;
    }

    bool EnsureReadback(const D3D12_RESOURCE_DESC& rd) {
        UINT64 total = 0;
        D3D12_RESOURCE_DESC copy_desc = rd;
        copy_desc.Format = TypedFormat(rd.Format);
        device_->GetCopyableFootprints(&copy_desc, 0, 1, 0, &footprint_, nullptr, nullptr, &total);
        capture_desc_ = copy_desc;
        if (readback_ && readback_size_ >= total) return true;
        readback_.Reset();
        D3D12_HEAP_PROPERTIES heap{D3D12_HEAP_TYPE_READBACK};
        D3D12_RESOURCE_DESC buf{};
        buf.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
        buf.Width = total;
        buf.Height = 1;
        buf.DepthOrArraySize = 1;
        buf.MipLevels = 1;
        buf.SampleDesc.Count = 1;
        buf.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
        if (FAILED(device_->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &buf,
                                                    D3D12_RESOURCE_STATE_COPY_DEST, nullptr,
                                                    IID_PPV_ARGS(&readback_)))) {
            return false;
        }
        readback_size_ = total;
        return true;
    }

    void HarvestCapture() {
        const CaptureKind kind = std::exchange(pending_, CaptureKind::None);
        void* data = nullptr;
        const D3D12_RANGE range{0, static_cast<SIZE_T>(readback_size_)};
        if (FAILED(readback_->Map(0, &range, &data))) return;
        const auto format = PixelFormatOf(capture_desc_.Format);
        if (format) {
            DeliverCapture(MakeFrame(static_cast<uint8_t*>(data) + footprint_.Offset, footprint_.Footprint.RowPitch,
                                     static_cast<uint32_t>(capture_desc_.Width), capture_desc_.Height, *format,
                                     pending_forced_),
                           kind);
        }
        const D3D12_RANGE written{0, 0};
        readback_->Unmap(0, &written);
    }

    bool WaitFor(UINT64 value) {
        if (fence_->GetCompletedValue() >= value) return true;
        fence_->SetEventOnCompletion(value, event_);
        return WaitForSingleObject(event_, kFenceTimeoutMs) == WAIT_OBJECT_0;
    }

    void WaitIdle() {
        if (!ready_) return;
        queue_->Signal(fence_.Get(), ++fence_counter_);
        WaitFor(fence_counter_);
    }

    ComPtr<ID3D12CommandQueue> queue_;
    ComPtr<ID3D12Device> device_;
    ComPtr<ID3D12Fence> fence_;
    HANDLE event_ = nullptr;
    UINT64 fence_counter_ = 0;
    bool ready_ = false;

    ComPtr<ID3D12DescriptorHeap> srv_heap_;
    ComPtr<ID3D12DescriptorHeap> rtv_heap_;
    ComPtr<ID3D12GraphicsCommandList> list_;
    std::vector<Frame> frames_;
    bool imgui_ready_ = false;
    DXGI_FORMAT imgui_format_ = DXGI_FORMAT_UNKNOWN;

    ComPtr<ID3D12Resource> readback_;
    UINT64 readback_size_ = 0;
    D3D12_PLACED_SUBRESOURCE_FOOTPRINT footprint_{};
    D3D12_RESOURCE_DESC capture_desc_{};
    CaptureKind pending_ = CaptureKind::None;
    bool pending_forced_ = false;
    UINT64 pending_value_ = 0;
};

} // namespace

std::unique_ptr<DxgiRenderer> CreateDx12Renderer(ID3D12CommandQueue* queue) {
    return std::make_unique<Dx12Renderer>(queue);
}

} // namespace igt::dx
