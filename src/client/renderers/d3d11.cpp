// D3D11 (and, through a template, D3D10) overlay renderer.
// Back buffer references are taken per present and released before returning, so the game can
// always resize or destroy its swapchain. Captures are copied into a staging texture and mapped
// without stalling on a later frame.

#include "renderers/renderers.h"

#include "logger.h"

#include "imgui.h"

#include <utility>

namespace igt::dx {

namespace {

// Thin per-API adapters so a single renderer implementation serves D3D10 and D3D11.
struct Api11 {
    using Device = ID3D11Device;
    using Texture = ID3D11Texture2D;
    using TextureDesc = D3D11_TEXTURE2D_DESC;
    using Rtv = ID3D11RenderTargetView;
    using RtvDesc = D3D11_RENDER_TARGET_VIEW_DESC;
    using Dsv = ID3D11DepthStencilView;
    static constexpr const char* kName = "D3D11";

    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> ctx;

    explicit Api11(ID3D11Device* d) : device(d) { d->GetImmediateContext(&ctx); }
    bool InitImGui() { return ImGui_ImplDX11_Init(device.Get(), ctx.Get()); }
    void ShutdownImGui() { ImGui_ImplDX11_Shutdown(); }
    void NewFrame() { ImGui_ImplDX11_NewFrame(); }
    void Draw(ImDrawData* dd) { ImGui_ImplDX11_RenderDrawData(dd); }

    static void StagingDesc(TextureDesc& d) {
        d.Usage = D3D11_USAGE_STAGING;
        d.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        d.BindFlags = 0;
    }
    static void ResolveDesc(TextureDesc& d) {
        d.Usage = D3D11_USAGE_DEFAULT;
        d.CPUAccessFlags = 0;
        d.BindFlags = 0;
    }
    static RtvDesc MakeRtvDesc(DXGI_FORMAT format, bool msaa) {
        RtvDesc r{};
        r.Format = format;
        r.ViewDimension = msaa ? D3D11_RTV_DIMENSION_TEXTURE2DMS : D3D11_RTV_DIMENSION_TEXTURE2D;
        return r;
    }
    HRESULT CreateTexture(const TextureDesc& d, Texture** out) { return device->CreateTexture2D(&d, nullptr, out); }
    HRESULT CreateRtv(Texture* t, const RtvDesc& d, Rtv** out) { return device->CreateRenderTargetView(t, &d, out); }
    void Resolve(Texture* dst, Texture* src, DXGI_FORMAT f) { ctx->ResolveSubresource(dst, 0, src, 0, f); }
    void Copy(Texture* dst, Texture* src) { ctx->CopyResource(dst, src); }
    void GetTargets(Rtv** rtv, Dsv** dsv) { ctx->OMGetRenderTargets(1, rtv, dsv); }
    void SetTargets(Rtv* const* rtv, Dsv* dsv) { ctx->OMSetRenderTargets(1, rtv, dsv); }

    // Returns S_OK with data, DXGI_ERROR_WAS_STILL_DRAWING, or an error.
    HRESULT Map(Texture* t, const void** data, size_t* pitch) {
        D3D11_MAPPED_SUBRESOURCE m{};
        const HRESULT hr = ctx->Map(t, 0, D3D11_MAP_READ, D3D11_MAP_FLAG_DO_NOT_WAIT, &m);
        *data = m.pData;
        *pitch = m.RowPitch;
        return hr;
    }
    void Unmap(Texture* t) { ctx->Unmap(t, 0); }
};

struct Api10 {
    using Device = ID3D10Device;
    using Texture = ID3D10Texture2D;
    using TextureDesc = D3D10_TEXTURE2D_DESC;
    using Rtv = ID3D10RenderTargetView;
    using RtvDesc = D3D10_RENDER_TARGET_VIEW_DESC;
    using Dsv = ID3D10DepthStencilView;
    static constexpr const char* kName = "D3D10";

    ComPtr<ID3D10Device> device;

    explicit Api10(ID3D10Device* d) : device(d) {}
    bool InitImGui() { return ImGui_ImplDX10_Init(device.Get()); }
    void ShutdownImGui() { ImGui_ImplDX10_Shutdown(); }
    void NewFrame() { ImGui_ImplDX10_NewFrame(); }
    void Draw(ImDrawData* dd) { ImGui_ImplDX10_RenderDrawData(dd); }

    static void StagingDesc(TextureDesc& d) {
        d.Usage = D3D10_USAGE_STAGING;
        d.CPUAccessFlags = D3D10_CPU_ACCESS_READ;
        d.BindFlags = 0;
    }
    static void ResolveDesc(TextureDesc& d) {
        d.Usage = D3D10_USAGE_DEFAULT;
        d.CPUAccessFlags = 0;
        d.BindFlags = 0;
    }
    static RtvDesc MakeRtvDesc(DXGI_FORMAT format, bool msaa) {
        RtvDesc r{};
        r.Format = format;
        r.ViewDimension = msaa ? D3D10_RTV_DIMENSION_TEXTURE2DMS : D3D10_RTV_DIMENSION_TEXTURE2D;
        return r;
    }
    HRESULT CreateTexture(const TextureDesc& d, Texture** out) { return device->CreateTexture2D(&d, nullptr, out); }
    HRESULT CreateRtv(Texture* t, const RtvDesc& d, Rtv** out) { return device->CreateRenderTargetView(t, &d, out); }
    void Resolve(Texture* dst, Texture* src, DXGI_FORMAT f) { device->ResolveSubresource(dst, 0, src, 0, f); }
    void Copy(Texture* dst, Texture* src) { device->CopyResource(dst, src); }
    void GetTargets(Rtv** rtv, Dsv** dsv) { device->OMGetRenderTargets(1, rtv, dsv); }
    void SetTargets(Rtv* const* rtv, Dsv* dsv) { device->OMSetRenderTargets(1, rtv, dsv); }

    HRESULT Map(Texture* t, const void** data, size_t* pitch) {
        D3D10_MAPPED_TEXTURE2D m{};
        const HRESULT hr = t->Map(0, D3D10_MAP_READ, D3D10_MAP_FLAG_DO_NOT_WAIT, &m);
        *data = m.pData;
        *pitch = m.RowPitch;
        return hr;
    }
    void Unmap(Texture* t) { t->Unmap(0); }
};

template <typename Api>
class ImmediateRenderer final : public DxgiRenderer {
public:
    explicit ImmediateRenderer(typename Api::Device* device) : api_(device) {
        SharedOverlay().MakeCurrent();
        ready_ = api_.InitImGui();
        IGT_LOG_INFO("%s overlay renderer %s", Api::kName, ready_ ? "initialized" : "failed to initialize");
    }

    ~ImmediateRenderer() override {
        if (!ready_) return;
        SharedOverlay().MakeCurrent();
        api_.ShutdownImGui();
    }

    void ReleaseBackBuffers() override {
        // Nothing references the back buffers between presents; an in-flight capture of the old
        // size is simply dropped.
        pending_ = CaptureKind::None;
    }

    void Present(IDXGISwapChain* sc) override {
        if (!ready_) return;
        DXGI_SWAP_CHAIN_DESC desc{};
        ComPtr<typename Api::Texture> back;
        if (FAILED(sc->GetDesc(&desc)) || FAILED(sc->GetBuffer(0, IID_PPV_ARGS(&back)))) return;
        typename Api::TextureDesc td{};
        back->GetDesc(&td);
        const DXGI_FORMAT format = TypedFormat(td.Format);
        const bool msaa = td.SampleDesc.Count > 1;

        if (td.Width != size_.Width || td.Height != size_.Height || td.Format != size_.Format) {
            size_ = td;
            staging_.Reset();
            resolve_.Reset();
            pending_ = CaptureKind::None;
        }

        Overlay& overlay = SharedOverlay();
        HarvestCapture();
        const FrameDecision decision = overlay.BeginFrame(SurfaceOf(desc, format));
        if (decision.capture && pending_ == CaptureKind::None) {
            StartCapture(back.Get(), td, format, msaa, CaptureKind::Ocr, decision.forced);
        }

        overlay.MakeCurrent();
        api_.NewFrame();
        ImDrawData* dd = overlay.Render();
        if (!dd) return;

        ComPtr<typename Api::Rtv> rtv;
        if (FAILED(api_.CreateRtv(back.Get(), Api::MakeRtvDesc(format, msaa), &rtv))) return;
        ComPtr<typename Api::Rtv> saved_rtv;
        ComPtr<typename Api::Dsv> saved_dsv;
        api_.GetTargets(&saved_rtv, &saved_dsv);
        api_.SetTargets(rtv.GetAddressOf(), nullptr);
        api_.Draw(dd);
        api_.SetTargets(saved_rtv.GetAddressOf(), saved_dsv.Get());
        if (pending_ == CaptureKind::None && TakeOverlayDumpTicket()) {
            StartCapture(back.Get(), td, format, msaa, CaptureKind::OverlayDump, false);
        }
    }

private:
    void StartCapture(typename Api::Texture* back, const typename Api::TextureDesc& td, DXGI_FORMAT format,
                      bool msaa, CaptureKind kind, bool forced) {
        if (!PixelFormatOf(format)) return;
        typename Api::TextureDesc d = td;
        d.Format = format;
        d.SampleDesc = {1, 0};
        d.MipLevels = 1;
        d.ArraySize = 1;
        d.MiscFlags = 0;
        if (!staging_) {
            typename Api::TextureDesc s = d;
            Api::StagingDesc(s);
            if (FAILED(api_.CreateTexture(s, &staging_))) return;
        }
        typename Api::Texture* source = back;
        if (msaa) {
            if (!resolve_) {
                typename Api::TextureDesc r = d;
                Api::ResolveDesc(r);
                if (FAILED(api_.CreateTexture(r, &resolve_))) return;
            }
            api_.Resolve(resolve_.Get(), back, format);
            source = resolve_.Get();
        }
        api_.Copy(staging_.Get(), source);
        pending_ = kind;
        pending_forced_ = forced;
    }

    void HarvestCapture() {
        if (pending_ == CaptureKind::None) return;
        const void* data = nullptr;
        size_t pitch = 0;
        const HRESULT hr = api_.Map(staging_.Get(), &data, &pitch);
        if (hr == DXGI_ERROR_WAS_STILL_DRAWING) return;
        const CaptureKind kind = std::exchange(pending_, CaptureKind::None);
        if (FAILED(hr)) return;
        const DXGI_FORMAT format = TypedFormat(size_.Format);
        DeliverCapture(MakeFrame(data, pitch, size_.Width, size_.Height, *PixelFormatOf(format), pending_forced_),
                       kind);
        api_.Unmap(staging_.Get());
    }

    Api api_;
    bool ready_ = false;
    typename Api::TextureDesc size_{};
    ComPtr<typename Api::Texture> staging_;
    ComPtr<typename Api::Texture> resolve_;
    CaptureKind pending_ = CaptureKind::None;
    bool pending_forced_ = false;
};

} // namespace

std::unique_ptr<DxgiRenderer> CreateDx11Renderer(ID3D11Device* device) {
    return std::make_unique<ImmediateRenderer<Api11>>(device);
}

std::unique_ptr<DxgiRenderer> CreateDx10Renderer(ID3D10Device* device) {
    return std::make_unique<ImmediateRenderer<Api10>>(device);
}

} // namespace igt::dx
