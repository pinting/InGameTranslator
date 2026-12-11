#include "overlay_renderer.h"
#include "logger.h"

#include <d3dcompiler.h>
#include <algorithm>
#include <cstring>

namespace igt {

namespace {

const char* kOverlayHlsl = R"(
struct VS_IN {
    float2 pos : POSITION;
    float2 uv  : TEXCOORD0;
    float4 col : COLOR0;
};

struct PS_IN {
    float4 pos : SV_POSITION;
    float2 uv  : TEXCOORD0;
    float4 col : COLOR0;
};

PS_IN VSMain(VS_IN input) {
    PS_IN output;
    output.pos = float4(input.pos, 0.0f, 1.0f);
    output.uv = input.uv;
    output.col = input.col;
    return output;
}

Texture2D fontTex : register(t0);
SamplerState fontSampler : register(s0);

float4 PSMain(PS_IN input) : SV_Target {
    if (input.uv.x < 0.0f) {
        return input.col;
    }
    float alpha = fontTex.Sample(fontSampler, input.uv).r;
    return float4(input.col.rgb, input.col.a * alpha);
}
)";

template <typename T>
void SafeRelease(T*& ptr) {
    if (ptr) {
        ptr->Release();
        ptr = nullptr;
    }
}

} // namespace

OverlayRendererDX11::OverlayRendererDX11(const Config& cfg) : cfg_(cfg) {}

OverlayRendererDX11::~OverlayRendererDX11() {
    Shutdown();
}

bool OverlayRendererDX11::Initialize(ID3D11Device* device, ID3D11DeviceContext* /*context*/) {
    if (initialized_) return true;
    if (!device) return false;
    device_ = device;

    if (!font_.Init(cfg_.font_path, cfg_.font_size)) {
        IGT_LOG_WARN("OverlayRendererDX11: FontAtlas::Init failed");
    }

    if (!CreatePipeline() || !CreateFontTexture()) {
        Shutdown();
        return false;
    }

    initialized_ = true;
    return true;
}

void OverlayRendererDX11::Shutdown() {
    SafeRelease(vb_);
    vb_capacity_ = 0;
    SafeRelease(font_srv_);
    SafeRelease(sampler_);
    SafeRelease(ds_state_);
    SafeRelease(rast_state_);
    SafeRelease(blend_state_);
    SafeRelease(input_layout_);
    SafeRelease(ps_);
    SafeRelease(vs_);
    device_ = nullptr;
    initialized_ = false;
}

bool OverlayRendererDX11::CreatePipeline() {
    ID3DBlob* vs_blob = nullptr;
    ID3DBlob* ps_blob = nullptr;
    ID3DBlob* err_blob = nullptr;

    HRESULT hr = D3DCompile(
        kOverlayHlsl, std::strlen(kOverlayHlsl),
        "overlay_dx11.hlsl", nullptr, nullptr,
        "VSMain", "vs_4_0", 0, 0, &vs_blob, &err_blob);
    if (FAILED(hr)) {
        if (err_blob) {
            IGT_LOG_ERROR("OverlayRendererDX11 VS compile error: %s",
                     static_cast<const char*>(err_blob->GetBufferPointer()));
            err_blob->Release();
        }
        return false;
    }
    if (err_blob) { err_blob->Release(); err_blob = nullptr; }

    hr = D3DCompile(
        kOverlayHlsl, std::strlen(kOverlayHlsl),
        "overlay_dx11.hlsl", nullptr, nullptr,
        "PSMain", "ps_4_0", 0, 0, &ps_blob, &err_blob);
    if (FAILED(hr)) {
        if (err_blob) {
            IGT_LOG_ERROR("OverlayRendererDX11 PS compile error: %s",
                     static_cast<const char*>(err_blob->GetBufferPointer()));
            err_blob->Release();
        }
        vs_blob->Release();
        return false;
    }
    if (err_blob) { err_blob->Release(); err_blob = nullptr; }

    hr = device_->CreateVertexShader(vs_blob->GetBufferPointer(), vs_blob->GetBufferSize(), nullptr, &vs_);
    if (SUCCEEDED(hr)) {
        hr = device_->CreatePixelShader(ps_blob->GetBufferPointer(), ps_blob->GetBufferSize(), nullptr, &ps_);
    }

    D3D11_INPUT_ELEMENT_DESC layout[] = {
        {"POSITION", 0, DXGI_FORMAT_R32G32_FLOAT, 0, offsetof(Vertex, x), D3D11_INPUT_PER_VERTEX_DATA, 0},
        {"TEXCOORD", 0, DXGI_FORMAT_R32G32_FLOAT, 0, offsetof(Vertex, u), D3D11_INPUT_PER_VERTEX_DATA, 0},
        {"COLOR",    0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, offsetof(Vertex, r), D3D11_INPUT_PER_VERTEX_DATA, 0},
    };
    if (SUCCEEDED(hr)) {
        hr = device_->CreateInputLayout(
            layout, 3, vs_blob->GetBufferPointer(), vs_blob->GetBufferSize(), &input_layout_);
    }

    vs_blob->Release();
    ps_blob->Release();
    if (FAILED(hr)) return false;

    D3D11_BLEND_DESC bd{};
    bd.RenderTarget[0].BlendEnable = TRUE;
    bd.RenderTarget[0].SrcBlend = D3D11_BLEND_SRC_ALPHA;
    bd.RenderTarget[0].DestBlend = D3D11_BLEND_INV_SRC_ALPHA;
    bd.RenderTarget[0].BlendOp = D3D11_BLEND_OP_ADD;
    bd.RenderTarget[0].SrcBlendAlpha = D3D11_BLEND_ONE;
    bd.RenderTarget[0].DestBlendAlpha = D3D11_BLEND_INV_SRC_ALPHA;
    bd.RenderTarget[0].BlendOpAlpha = D3D11_BLEND_OP_ADD;
    bd.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
    if (FAILED(device_->CreateBlendState(&bd, &blend_state_))) return false;

    D3D11_RASTERIZER_DESC rd{};
    rd.FillMode = D3D11_FILL_SOLID;
    rd.CullMode = D3D11_CULL_NONE;
    rd.ScissorEnable = FALSE;
    rd.DepthClipEnable = TRUE;
    if (FAILED(device_->CreateRasterizerState(&rd, &rast_state_))) return false;

    D3D11_DEPTH_STENCIL_DESC dsd{};
    dsd.DepthEnable = FALSE;
    dsd.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ZERO;
    dsd.DepthFunc = D3D11_COMPARISON_ALWAYS;
    if (FAILED(device_->CreateDepthStencilState(&dsd, &ds_state_))) return false;

    D3D11_SAMPLER_DESC sd{};
    sd.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
    sd.AddressU = D3D11_TEXTURE_ADDRESS_CLAMP;
    sd.AddressV = D3D11_TEXTURE_ADDRESS_CLAMP;
    sd.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
    sd.ComparisonFunc = D3D11_COMPARISON_ALWAYS;
    if (FAILED(device_->CreateSamplerState(&sd, &sampler_))) return false;

    return true;
}

bool OverlayRendererDX11::CreateFontTexture() {
    uint32_t w = font_.Width();
    uint32_t h = font_.Height();
    const uint8_t* pixels = font_.Pixels().data();
    if (w == 0 || h == 0 || !pixels) return false;

    D3D11_TEXTURE2D_DESC td{};
    td.Width = w;
    td.Height = h;
    td.MipLevels = 1;
    td.ArraySize = 1;
    td.Format = DXGI_FORMAT_R8_UNORM;
    td.SampleDesc.Count = 1;
    td.Usage = D3D11_USAGE_IMMUTABLE;
    td.BindFlags = D3D11_BIND_SHADER_RESOURCE;

    D3D11_SUBRESOURCE_DATA init{};
    init.pSysMem = pixels;
    init.SysMemPitch = w;

    ID3D11Texture2D* tex = nullptr;
    HRESULT hr = device_->CreateTexture2D(&td, &init, &tex);
    if (FAILED(hr)) return false;

    D3D11_SHADER_RESOURCE_VIEW_DESC srvd{};
    srvd.Format = DXGI_FORMAT_R8_UNORM;
    srvd.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
    srvd.Texture2D.MipLevels = 1;
    hr = device_->CreateShaderResourceView(tex, &srvd, &font_srv_);
    tex->Release();
    return SUCCEEDED(hr);
}

void OverlayRendererDX11::AppendQuad(
    std::vector<Vertex>& verts,
    float x0, float y0, float x1, float y1,
    float u0, float v0, float u1, float v1,
    float r, float g, float b, float a,
    uint32_t screen_w, uint32_t screen_h) {
    float nx0 = (x0 / static_cast<float>(screen_w)) * 2.0f - 1.0f;
    float ny0 = 1.0f - (y0 / static_cast<float>(screen_h)) * 2.0f;
    float nx1 = (x1 / static_cast<float>(screen_w)) * 2.0f - 1.0f;
    float ny1 = 1.0f - (y1 / static_cast<float>(screen_h)) * 2.0f;

    verts.push_back({nx0, ny0, u0, v0, r, g, b, a});
    verts.push_back({nx1, ny0, u1, v0, r, g, b, a});
    verts.push_back({nx1, ny1, u1, v1, r, g, b, a});

    verts.push_back({nx0, ny0, u0, v0, r, g, b, a});
    verts.push_back({nx1, ny1, u1, v1, r, g, b, a});
    verts.push_back({nx0, ny1, u0, v1, r, g, b, a});
}

void OverlayRendererDX11::AppendText(
    std::vector<Vertex>& verts,
    const std::string& text,
    float x, float y,
    float scale,
    float r, float g, float b, float a,
    uint32_t screen_w, uint32_t screen_h) {
    font_.EnsureGlyphsForString(text);
    float s = scale * (cfg_.font_size / std::max(1.0f, font_.BakePixelHeight()));
    float cursor_x = x;
    float baseline_y = y + font_.Ascent() * s;
    const char* ptr = text.data();
    const char* end = ptr + text.size();
    while (ptr < end) {
        uint32_t cp = NextUtf8Codepoint(ptr, end);
        if (cp == '\n') {
            cursor_x = x;
            baseline_y += font_.LineHeight() * s;
            continue;
        }
        const GlyphInfo& glyph = font_.GetGlyph(cp);
        float x0 = cursor_x + glyph.xoff * s;
        float y0 = baseline_y + glyph.yoff * s;
        float x1 = x0 + glyph.width * s;
        float y1 = y0 + glyph.height * s;
        AppendQuad(verts, x0, y0, x1, y1, glyph.u0, glyph.v0, glyph.u1, glyph.v1,
                   r, g, b, a, screen_w, screen_h);
        cursor_x += glyph.advance * s;
    }
}

void OverlayRendererDX11::Render(
    ID3D11DeviceContext* context,
    ID3D11RenderTargetView* rtv,
    uint32_t screen_w,
    uint32_t screen_h,
    const ClientSnapshot& snapshot,
    bool show_overlay) {
    if (!initialized_ || !context || !rtv || screen_w == 0 || screen_h == 0) return;

    std::vector<Vertex> verts;
    verts.reserve(1024);

    if (show_overlay) {
        for (const auto& box : snapshot.entries) {
            const std::string& text = box.translation.empty() ? box.message : box.translation;
            if (text.empty()) continue;
            float bx = static_cast<float>(box.x);
            float by = static_cast<float>(box.y);
            float scale = 1.0f;
            if (cfg_.stretch_to_box && box.h > 0.0f) {
                scale = std::clamp(box.h / std::max(1.0f, cfg_.font_size), 0.5f, 3.0f);
            }
            if (cfg_.draw_backdrop) {
                AppendQuad(
                    verts,
                    bx - 4.0f, by - 2.0f,
                    bx + box.w + 4.0f, by + box.h + 2.0f,
                    -1.0f, -1.0f, -1.0f, -1.0f,
                    0.04f, 0.06f, 0.10f, 0.78f,
                    screen_w, screen_h);
            }
            if (cfg_.shadow_radius > 0.0f) {
                AppendText(
                    verts, text,
                    bx + cfg_.shadow_radius, by + cfg_.shadow_radius,
                    scale, 0.0f, 0.0f, 0.0f, 0.85f,
                    screen_w, screen_h);
            }
            AppendText(
                verts, text,
                bx, by,
                scale, 0.96f, 0.98f, 1.0f, 1.0f,
                screen_w, screen_h);
        }
    }

    std::string status_text;
    switch (snapshot.status) {
        case ClientStatus::Ready: status_text = "IGT Ready"; break;
        case ClientStatus::InProgress: status_text = "IGT Translating..."; break;
        case ClientStatus::Done: status_text = "IGT Done"; break;
        case ClientStatus::Error: status_text = snapshot.last_error.empty() ? "IGT Error" : ("IGT Error: " + snapshot.last_error); break;
    }
    if (cfg_.show_status_badge && !status_text.empty()) {
        float bx = 12.0f;
        float by = 12.0f;
        float bw = std::min(420.0f, static_cast<float>(status_text.size()) * 9.0f + 20.0f);
        float bh = 28.0f;
        AppendQuad(verts, bx, by, bx + bw, by + bh,
                   -1.0f, -1.0f, -1.0f, -1.0f,
                   0.05f, 0.08f, 0.13f, 0.78f,
                   screen_w, screen_h);
        AppendText(verts, status_text, bx + 8.0f, by + 4.0f, 0.75f,
                   0.85f, 0.95f, 1.0f, 0.95f, screen_w, screen_h);
    }

    if (verts.empty()) return;

    if (verts.size() > vb_capacity_) {
        SafeRelease(vb_);
        vb_capacity_ = std::max<size_t>(verts.size() * 2, 2048);
        D3D11_BUFFER_DESC bdesc{};
        bdesc.ByteWidth = static_cast<UINT>(vb_capacity_ * sizeof(Vertex));
        bdesc.Usage = D3D11_USAGE_DYNAMIC;
        bdesc.BindFlags = D3D11_BIND_VERTEX_BUFFER;
        bdesc.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
        if (FAILED(device_->CreateBuffer(&bdesc, nullptr, &vb_))) {
            vb_capacity_ = 0;
            return;
        }
    }

    D3D11_MAPPED_SUBRESOURCE mapped{};
    if (SUCCEEDED(context->Map(vb_, 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped))) {
        std::memcpy(mapped.pData, verts.data(), verts.size() * sizeof(Vertex));
        context->Unmap(vb_, 0);
    } else {
        return;
    }

    D3D11_VIEWPORT vp{};
    vp.Width = static_cast<float>(screen_w);
    vp.Height = static_cast<float>(screen_h);
    vp.MaxDepth = 1.0f;

    UINT stride = sizeof(Vertex);
    UINT offset = 0;
    context->OMSetRenderTargets(1, &rtv, nullptr);
    context->RSSetViewports(1, &vp);
    context->IASetInputLayout(input_layout_);
    context->IASetVertexBuffers(0, 1, &vb_, &stride, &offset);
    context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    context->VSSetShader(vs_, nullptr, 0);
    context->PSSetShader(ps_, nullptr, 0);
    context->PSSetShaderResources(0, 1, &font_srv_);
    context->PSSetSamplers(0, 1, &sampler_);
    context->OMSetBlendState(blend_state_, nullptr, 0xFFFFFFFF);
    context->RSSetState(rast_state_);
    context->OMSetDepthStencilState(ds_state_, 0);

    context->Draw(static_cast<UINT>(verts.size()), 0);
}

} // namespace igt
