// D3D9 overlay renderer.
//
// Captures: back buffer -> (StretchRect into a plain render target, resolving MSAA) -> an event
// query marks the copy; once it has completed, GetRenderTargetData reads it without stalling the
// game's frame.

#include "renderers/renderers.h"

#include "logger.h"

#include "imgui.h"

#include <utility>

namespace igt::dx {

namespace {

std::optional<PixelFormat> PixelFormatOf(D3DFORMAT format) {
    switch (format) {
        case D3DFMT_A8R8G8B8:
        case D3DFMT_X8R8G8B8: return PixelFormat::BGRA8;
        case D3DFMT_A8B8G8R8:
        case D3DFMT_X8B8G8R8: return PixelFormat::RGBA8;
        case D3DFMT_A2R10G10B10: return PixelFormat::A2R10G10B10;
        case D3DFMT_A2B10G10R10: return PixelFormat::A2B10G10R10;
        case D3DFMT_A16B16G16R16F: return PixelFormat::RGBA16F;
        default: return std::nullopt;
    }
}

class Renderer9 final : public D3D9Renderer {
public:
    explicit Renderer9(IDirect3DDevice9* device) : device_(device) {
        SharedOverlay().MakeCurrent();
        ready_ = ImGui_ImplDX9_Init(device);
        IGT_LOG_INFO("D3D9 overlay renderer %s", ready_ ? "initialized" : "failed to initialize");
    }

    ~Renderer9() override {
        ReleaseResources();
        if (!ready_) return;
        SharedOverlay().MakeCurrent();
        ImGui_ImplDX9_Shutdown();
    }

    IDirect3DDevice9* device() const override { return device_.Get(); }

    // D3DPOOL_DEFAULT resources must be gone before Reset.
    void ReleaseResources() override {
        copy_.Reset();
        sysmem_.Reset();
        query_.Reset();
        pending_ = CaptureKind::None;
        if (ready_) {
            SharedOverlay().MakeCurrent();
            ImGui_ImplDX9_InvalidateDeviceObjects(); // recreated by the next NewFrame
        }
    }

    void Present(IDirect3DSwapChain9* swapchain) override {
        if (!ready_ || device_->TestCooperativeLevel() != D3D_OK) return;
        ComPtr<IDirect3DSurface9> back;
        D3DPRESENT_PARAMETERS pp{};
        if (FAILED(swapchain->GetBackBuffer(0, D3DBACKBUFFER_TYPE_MONO, &back)) ||
            FAILED(swapchain->GetPresentParameters(&pp))) {
            return;
        }
        D3DSURFACE_DESC sd{};
        back->GetDesc(&sd);
        if (sd.Width != desc_.Width || sd.Height != desc_.Height || sd.Format != desc_.Format) {
            copy_.Reset();
            sysmem_.Reset();
            pending_ = CaptureKind::None;
            desc_ = sd;
        }

        HWND window = pp.hDeviceWindow;
        if (!window) {
            D3DDEVICE_CREATION_PARAMETERS cp{};
            if (SUCCEEDED(device_->GetCreationParameters(&cp))) window = cp.hFocusWindow;
        }

        Overlay& overlay = SharedOverlay();
        HarvestCapture();
        const FrameDecision decision = overlay.BeginFrame({sd.Width, sd.Height, false, window});
        if (decision.capture && pending_ == CaptureKind::None) {
            StartCapture(back.Get(), CaptureKind::Ocr, decision.forced);
        }

        overlay.MakeCurrent();
        ImGui_ImplDX9_NewFrame();
        ImDrawData* dd = overlay.Render();
        if (!dd) return;

        // Preserve every bit of game state: render target, sRGB write, scene state.
        ComPtr<IDirect3DStateBlock9> state;
        if (FAILED(device_->CreateStateBlock(D3DSBT_ALL, &state))) return;
        ComPtr<IDirect3DSurface9> saved_rt;
        device_->GetRenderTarget(0, &saved_rt);
        device_->SetRenderTarget(0, back.Get());
        device_->SetRenderState(D3DRS_SRGBWRITEENABLE, FALSE);
        if (SUCCEEDED(device_->BeginScene())) {
            ImGui_ImplDX9_RenderDrawData(dd);
            device_->EndScene();
        }
        state->Apply();
        if (saved_rt) device_->SetRenderTarget(0, saved_rt.Get());
        if (pending_ == CaptureKind::None && TakeOverlayDumpTicket()) {
            StartCapture(back.Get(), CaptureKind::OverlayDump, false);
        }
    }

private:
    void StartCapture(IDirect3DSurface9* back, CaptureKind kind, bool forced) {
        if (!PixelFormatOf(desc_.Format)) return;
        if (!copy_ && FAILED(device_->CreateRenderTarget(desc_.Width, desc_.Height, desc_.Format,
                                                          D3DMULTISAMPLE_NONE, 0, FALSE, &copy_, nullptr))) {
            return;
        }
        if (!sysmem_ && FAILED(device_->CreateOffscreenPlainSurface(desc_.Width, desc_.Height, desc_.Format,
                                                                     D3DPOOL_SYSTEMMEM, &sysmem_, nullptr))) {
            return;
        }
        if (!query_) device_->CreateQuery(D3DQUERYTYPE_EVENT, &query_);
        if (FAILED(device_->StretchRect(back, nullptr, copy_.Get(), nullptr, D3DTEXF_NONE))) return;
        if (query_) query_->Issue(D3DISSUE_END);
        pending_ = kind;
        pending_forced_ = forced;
    }

    void HarvestCapture() {
        if (pending_ == CaptureKind::None) return;
        if (query_ && query_->GetData(nullptr, 0, D3DGETDATA_FLUSH) == S_FALSE) return; // still copying
        const CaptureKind kind = std::exchange(pending_, CaptureKind::None);
        D3DLOCKED_RECT lr{};
        if (FAILED(device_->GetRenderTargetData(copy_.Get(), sysmem_.Get())) ||
            FAILED(sysmem_->LockRect(&lr, nullptr, D3DLOCK_READONLY))) {
            return;
        }
        DeliverCapture(MakeFrame(lr.pBits, static_cast<size_t>(lr.Pitch), desc_.Width, desc_.Height,
                                 *PixelFormatOf(desc_.Format), pending_forced_),
                       kind);
        sysmem_->UnlockRect();
    }

    ComPtr<IDirect3DDevice9> device_;
    bool ready_ = false;
    D3DSURFACE_DESC desc_{};
    ComPtr<IDirect3DSurface9> copy_;
    ComPtr<IDirect3DSurface9> sysmem_;
    ComPtr<IDirect3DQuery9> query_;
    CaptureKind pending_ = CaptureKind::None;
    bool pending_forced_ = false;
};

} // namespace

std::unique_ptr<D3D9Renderer> CreateD3D9Renderer(IDirect3DDevice9* device) {
    return std::make_unique<Renderer9>(device);
}

} // namespace igt::dx
