#include "imgui_overlay.h"
#include "logger.h"

#include "imgui.h"

#include <d3dcompiler.h>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>

namespace igt {

namespace {

const char* kImGuiHlsl = R"(
cbuffer vertexBuffer : register(b0) {
    float4x4 ProjectionMatrix;
};

struct VS_INPUT {
    float2 pos : POSITION;
    float4 col : COLOR0;
    float2 uv  : TEXCOORD0;
};

struct PS_INPUT {
    float4 pos : SV_POSITION;
    float4 col : COLOR0;
    float2 uv  : TEXCOORD0;
};

PS_INPUT VSMain(VS_INPUT input) {
    PS_INPUT output;
    output.pos = mul(ProjectionMatrix, float4(input.pos.xy, 0.f, 1.f));
    output.col = input.col;
    output.uv  = input.uv;
    return output;
}

sampler sampler0 : register(s0);
Texture2D texture0 : register(t0);

float4 PSMain(PS_INPUT input) : SV_Target {
    return input.col * texture0.Sample(sampler0, input.uv);
}
)";

template <typename T>
void SafeRelease(T*& ptr) {
    if (ptr) {
        ptr->Release();
        ptr = nullptr;
    }
}

float SrgbChannelToLinear(float c) {
    c = std::clamp(c, 0.0f, 1.0f);
    return (c <= 0.04045f) ? (c / 12.92f) : std::pow((c + 0.055f) / 1.055f, 2.4f);
}

ImVec4 MakeColor(float r, float g, float b, float a, bool is_srgb) {
    if (is_srgb) {
        return ImVec4(
            SrgbChannelToLinear(r),
            SrgbChannelToLinear(g),
            SrgbChannelToLinear(b),
            a);
    }
    return ImVec4(r, g, b, a);
}

} // namespace

ImGuiOverlayDX11::ImGuiOverlayDX11(const Config& cfg) : cfg_(cfg) {}

ImGuiOverlayDX11::~ImGuiOverlayDX11() {
    Shutdown();
}

void ImGuiOverlayDX11::LoadFonts() {
    ImGuiIO& io = ImGui::GetIO();
    if (!cfg_.font_path.empty()) {
        static const ImWchar kRanges[] = {
            0x0020, 0x00FF,
            0x0100, 0x017F,
            0x0400, 0x052F,
            0x2000, 0x206F,
            0,
        };
        float px_size = std::clamp(cfg_.font_size * 0.72f, 14.0f, 32.0f);
        if (io.Fonts->AddFontFromFileTTF(cfg_.font_path.c_str(), px_size, nullptr, kRanges)) {
            IGT_LOG_INFO("ImGuiOverlayDX11 loaded TTF font: %s (%.1fpx)", cfg_.font_path.c_str(), px_size);
            return;
        }
    }
    io.Fonts->AddFontDefault();
}

void ImGuiOverlayDX11::ApplyTheme(bool is_srgb) {
    ImGuiStyle& st = ImGui::GetStyle();
    st.WindowRounding = 8.0f;
    st.ChildRounding = 5.0f;
    st.FrameRounding = 4.0f;
    st.ScrollbarRounding = 6.0f;
    st.WindowPadding = ImVec2(10.0f, 8.0f);
    st.ItemSpacing = ImVec2(6.0f, 5.0f);
    st.WindowBorderSize = 1.0f;
    st.ScrollbarSize = 10.0f;

    auto& cols = st.Colors;
    cols[ImGuiCol_WindowBg]      = MakeColor(0.05f, 0.07f, 0.11f, cfg_.window_alpha, is_srgb);
    cols[ImGuiCol_ChildBg]       = MakeColor(0.03f, 0.05f, 0.08f, 0.65f, is_srgb);
    cols[ImGuiCol_Border]        = MakeColor(0.28f, 0.46f, 0.68f, 0.65f, is_srgb);
    cols[ImGuiCol_TitleBg]       = MakeColor(0.07f, 0.11f, 0.18f, 0.97f, is_srgb);
    cols[ImGuiCol_TitleBgActive] = MakeColor(0.09f, 0.15f, 0.25f, 0.98f, is_srgb);
    cols[ImGuiCol_Text]          = MakeColor(0.92f, 0.96f, 1.00f, 1.00f, is_srgb);
    cols[ImGuiCol_TextDisabled]  = MakeColor(0.55f, 0.63f, 0.72f, 1.00f, is_srgb);
    cols[ImGuiCol_Button]        = MakeColor(0.15f, 0.25f, 0.38f, 0.85f, is_srgb);
    cols[ImGuiCol_ButtonHovered] = MakeColor(0.22f, 0.38f, 0.58f, 0.95f, is_srgb);
    cols[ImGuiCol_ButtonActive]  = MakeColor(0.18f, 0.48f, 0.72f, 1.00f, is_srgb);
    cols[ImGuiCol_Separator]     = MakeColor(0.25f, 0.36f, 0.50f, 0.45f, is_srgb);
    cols[ImGuiCol_ScrollbarBg]   = MakeColor(0.04f, 0.05f, 0.08f, 0.40f, is_srgb);
    cols[ImGuiCol_ScrollbarGrab] = MakeColor(0.25f, 0.42f, 0.62f, 0.75f, is_srgb);
    applied_srgb_theme_ = is_srgb;
}

bool ImGuiOverlayDX11::CreateDeviceObjects() {
    ID3DBlob* vs_blob = nullptr;
    ID3DBlob* ps_blob = nullptr;
    ID3DBlob* err_blob = nullptr;

    HRESULT hr = D3DCompile(
        kImGuiHlsl, std::strlen(kImGuiHlsl),
        "imgui_dx11.hlsl", nullptr, nullptr,
        "VSMain", "vs_4_0", 0, 0, &vs_blob, &err_blob);
    if (FAILED(hr)) {
        if (err_blob) {
            IGT_LOG_ERROR("ImGuiOverlayDX11 VS compile error: %s",
                     static_cast<const char*>(err_blob->GetBufferPointer()));
            err_blob->Release();
        }
        return false;
    }
    if (err_blob) { err_blob->Release(); err_blob = nullptr; }

    hr = D3DCompile(
        kImGuiHlsl, std::strlen(kImGuiHlsl),
        "imgui_dx11.hlsl", nullptr, nullptr,
        "PSMain", "ps_4_0", 0, 0, &ps_blob, &err_blob);
    if (FAILED(hr)) {
        if (err_blob) {
            IGT_LOG_ERROR("ImGuiOverlayDX11 PS compile error: %s",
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
        {"POSITION", 0, DXGI_FORMAT_R32G32_FLOAT,   0, offsetof(ImDrawVert, pos), D3D11_INPUT_PER_VERTEX_DATA, 0},
        {"TEXCOORD", 0, DXGI_FORMAT_R32G32_FLOAT,   0, offsetof(ImDrawVert, uv),  D3D11_INPUT_PER_VERTEX_DATA, 0},
        {"COLOR",    0, DXGI_FORMAT_R8G8B8A8_UNORM, 0, offsetof(ImDrawVert, col), D3D11_INPUT_PER_VERTEX_DATA, 0},
    };
    if (SUCCEEDED(hr)) {
        hr = device_->CreateInputLayout(
            layout, 3, vs_blob->GetBufferPointer(), vs_blob->GetBufferSize(), &input_layout_);
    }

    vs_blob->Release();
    ps_blob->Release();
    if (FAILED(hr)) return false;

    D3D11_BUFFER_DESC cbd{};
    cbd.ByteWidth = 16 * sizeof(float);
    cbd.Usage = D3D11_USAGE_DYNAMIC;
    cbd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    cbd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    if (FAILED(device_->CreateBuffer(&cbd, nullptr, &cb_))) return false;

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
    rd.ScissorEnable = TRUE;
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

    return CreateFontsTexture();
}

bool ImGuiOverlayDX11::CreateFontsTexture() {
    ImGuiIO& io = ImGui::GetIO();
    unsigned char* pixels = nullptr;
    int width = 0, height = 0;
    io.Fonts->GetTexDataAsRGBA32(&pixels, &width, &height);
    if (!pixels || width <= 0 || height <= 0) return false;

    D3D11_TEXTURE2D_DESC td{};
    td.Width = static_cast<UINT>(width);
    td.Height = static_cast<UINT>(height);
    td.MipLevels = 1;
    td.ArraySize = 1;
    td.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    td.SampleDesc.Count = 1;
    td.Usage = D3D11_USAGE_DEFAULT;
    td.BindFlags = D3D11_BIND_SHADER_RESOURCE;

    D3D11_SUBRESOURCE_DATA sub{};
    sub.pSysMem = pixels;
    sub.SysMemPitch = static_cast<UINT>(width * 4);

    ID3D11Texture2D* tex = nullptr;
    HRESULT hr = device_->CreateTexture2D(&td, &sub, &tex);
    if (FAILED(hr)) return false;

    D3D11_SHADER_RESOURCE_VIEW_DESC srvd{};
    srvd.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    srvd.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
    srvd.Texture2D.MipLevels = 1;
    hr = device_->CreateShaderResourceView(tex, &srvd, &font_srv_);
    tex->Release();
    if (FAILED(hr)) return false;

    io.Fonts->SetTexID(reinterpret_cast<ImTextureID>(font_srv_));
    return true;
}

bool ImGuiOverlayDX11::EnsureInitialized(ID3D11Device* device, HWND hwnd, bool is_srgb) {
    if (initialized_ && device_ == device) {
        if (applied_srgb_theme_ != is_srgb) {
            ImGui::SetCurrentContext(ctx_);
            ApplyTheme(is_srgb);
        }
        return true;
    }

    if (initialized_) {
        Shutdown();
    }
    if (!device) return false;

    device_ = device;
    hwnd_ = hwnd;

    ctx_ = ImGui::CreateContext();
    ImGui::SetCurrentContext(ctx_);
    ImGuiIO& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.LogFilename = nullptr;
    io.BackendFlags |= ImGuiBackendFlags_RendererHasVtxOffset;

    LoadFonts();
    ApplyTheme(is_srgb);

    if (!CreateDeviceObjects()) {
        Shutdown();
        return false;
    }

    initialized_ = true;
    return true;
}

void ImGuiOverlayDX11::Shutdown() {
    SafeRelease(vb_);
    SafeRelease(ib_);
    vb_size_ = 0;
    ib_size_ = 0;
    SafeRelease(font_srv_);
    SafeRelease(sampler_);
    SafeRelease(ds_state_);
    SafeRelease(rast_state_);
    SafeRelease(blend_state_);
    SafeRelease(cb_);
    SafeRelease(input_layout_);
    SafeRelease(ps_);
    SafeRelease(vs_);

    if (ctx_) {
        ImGui::SetCurrentContext(ctx_);
        ImGui::DestroyContext(ctx_);
        ctx_ = nullptr;
    }
    device_ = nullptr;
    hwnd_ = nullptr;
    initialized_ = false;
}

ImGuiUiActions ImGuiOverlayDX11::Render(
    ID3D11DeviceContext* context,
    ID3D11RenderTargetView* rtv,
    const ImGuiFeedViewState& state) {
    ImGuiUiActions actions{};
    if (!initialized_ || !ctx_ || !context || !rtv) return actions;

    ImGui::SetCurrentContext(ctx_);
    ImGuiIO& io = ImGui::GetIO();
    io.DisplaySize = ImVec2(static_cast<float>(state.screen_w), static_cast<float>(state.screen_h));
    io.DeltaTime = std::clamp(state.delta_time, 1.0f / 240.0f, 0.25f);
    io.MouseDrawCursor = state.interactive;

    if (state.interactive && hwnd_) {
        POINT pt{};
        if (GetCursorPos(&pt) && ScreenToClient(hwnd_, &pt)) {
            io.AddMousePosEvent(static_cast<float>(pt.x), static_cast<float>(pt.y));
        }
        io.AddMouseButtonEvent(0, (GetAsyncKeyState(VK_LBUTTON) & 0x8000) != 0);
        io.AddMouseButtonEvent(1, (GetAsyncKeyState(VK_RBUTTON) & 0x8000) != 0);
    } else if (state.input && state.interactive) {
        io.AddMousePosEvent(state.input->mouse_x, state.input->mouse_y);
        io.AddMouseButtonEvent(0, state.input->mouse_left);
    } else {
        io.AddMousePosEvent(-1.0f, -1.0f);
        io.AddMouseButtonEvent(0, false);
        io.AddMouseButtonEvent(1, false);
    }

    ImGui::NewFrame();

    const float win_w = std::min(cfg_.window_w, static_cast<float>(state.screen_w) - 24.0f);
    const float win_h = std::min(cfg_.window_h, static_cast<float>(state.screen_h) - 24.0f);
    const float pos_x = (cfg_.window_x >= 0.0f)
        ? cfg_.window_x
        : static_cast<float>(state.screen_w) - win_w - 16.0f;
    const float pos_y = (cfg_.window_y >= 0.0f)
        ? cfg_.window_y
        : static_cast<float>(state.screen_h) - win_h - 16.0f;

    ImGui::SetNextWindowPos(ImVec2(std::max(8.0f, pos_x), std::max(8.0f, pos_y)), ImGuiCond_FirstUseEver);
    ImGui::SetNextWindowSize(ImVec2(std::max(240.0f, win_w), std::max(140.0f, win_h)), ImGuiCond_FirstUseEver);

    ImGuiWindowFlags flags = ImGuiWindowFlags_NoCollapse;
    if (!state.interactive) {
        flags |= ImGuiWindowFlags_NoInputs;
    }

    if (ImGui::Begin("InGameTranslator Live Feed", nullptr, flags)) {
        const bool online = state.snapshot ? state.snapshot->status != ClientStatus::Error : false;
        ImVec4 dot_col = online
            ? MakeColor(0.25f, 0.90f, 0.45f, 1.0f, state.is_srgb)
            : MakeColor(0.95f, 0.35f, 0.30f, 1.0f, state.is_srgb);
        ImGui::TextColored(dot_col, "%s", online ? "[ON]" : "[OFF]");
        ImGui::SameLine();
        ImGui::TextDisabled("%s | %s",
                            state.auto_scan ? "Auto" : "Paused",
                            GuiModeName(state.gui_mode));
        if (state.interactive) {
            ImGui::SameLine();
            ImGui::TextColored(MakeColor(0.95f, 0.80f, 0.25f, 1.0f, state.is_srgb), "[Mouse]");
        }

        if (ImGui::SmallButton(state.auto_scan ? "Pause" : "Resume")) {
            actions.clicked_toggle_auto = true;
        }
        ImGui::SameLine();
        if (ImGui::SmallButton("Scan")) {
            actions.clicked_scan_now = true;
        }
        ImGui::SameLine();
        if (ImGui::SmallButton(state.show_source ? "Src:On" : "Src:Off")) {
            actions.clicked_toggle_source = true;
        }
        ImGui::SameLine();
        if (ImGui::SmallButton("Mode")) {
            actions.clicked_cycle_mode = true;
        }
        ImGui::SameLine();
        if (ImGui::SmallButton("Clear")) {
            actions.clicked_clear = true;
        }

        ImGui::Separator();

        if (ImGui::BeginChild("FeedScroll", ImVec2(0, 0), false)) {
            if (state.snapshot && !state.snapshot->feed.empty()) {
                for (const auto& entry : state.snapshot->feed) {
                    if (state.show_source && !entry.message.empty()) {
                        ImGui::TextWrapped("%s", entry.message.c_str());
                        ImGui::PushStyleColor(
                            ImGuiCol_Text,
                            MakeColor(0.55f, 0.88f, 1.0f, 1.0f, state.is_srgb));
                        ImGui::TextWrapped("-> %s", entry.translation.c_str());
                        ImGui::PopStyleColor();
                    } else {
                        ImGui::TextWrapped("%s", entry.translation.c_str());
                    }
                    ImGui::Spacing();
                }
                if (state.snapshot->feed_revision != last_seen_feed_rev_) {
                    ImGui::SetScrollHereY(1.0f);
                    last_seen_feed_rev_ = state.snapshot->feed_revision;
                }
            } else {
                ImGui::TextDisabled("Waiting for on-screen text...");
            }
        }
        ImGui::EndChild();
    }
    ImGui::End();

    ImGui::Render();
    RenderDrawData(context, rtv);
    return actions;
}

void ImGuiOverlayDX11::RenderDrawData(ID3D11DeviceContext* context, ID3D11RenderTargetView* rtv) {
    ImDrawData* draw_data = ImGui::GetDrawData();
    if (!draw_data || draw_data->DisplaySize.x <= 0.0f || draw_data->DisplaySize.y <= 0.0f) {
        return;
    }

    if (!vb_ || vb_size_ < draw_data->TotalVtxCount) {
        SafeRelease(vb_);
        vb_size_ = draw_data->TotalVtxCount + 5000;
        D3D11_BUFFER_DESC desc{};
        desc.Usage = D3D11_USAGE_DYNAMIC;
        desc.ByteWidth = static_cast<UINT>(vb_size_ * sizeof(ImDrawVert));
        desc.BindFlags = D3D11_BIND_VERTEX_BUFFER;
        desc.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
        if (FAILED(device_->CreateBuffer(&desc, nullptr, &vb_))) return;
    }

    if (!ib_ || ib_size_ < draw_data->TotalIdxCount) {
        SafeRelease(ib_);
        ib_size_ = draw_data->TotalIdxCount + 10000;
        D3D11_BUFFER_DESC desc{};
        desc.Usage = D3D11_USAGE_DYNAMIC;
        desc.ByteWidth = static_cast<UINT>(ib_size_ * sizeof(ImDrawIdx));
        desc.BindFlags = D3D11_BIND_INDEX_BUFFER;
        desc.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
        if (FAILED(device_->CreateBuffer(&desc, nullptr, &ib_))) return;
    }

    D3D11_MAPPED_SUBRESOURCE vtx_res{}, idx_res{};
    if (FAILED(context->Map(vb_, 0, D3D11_MAP_WRITE_DISCARD, 0, &vtx_res))) return;
    if (FAILED(context->Map(ib_, 0, D3D11_MAP_WRITE_DISCARD, 0, &idx_res))) {
        context->Unmap(vb_, 0);
        return;
    }

    ImDrawVert* vtx_dst = static_cast<ImDrawVert*>(vtx_res.pData);
    ImDrawIdx* idx_dst = static_cast<ImDrawIdx*>(idx_res.pData);
    for (int n = 0; n < draw_data->CmdListsCount; ++n) {
        const ImDrawList* cmd_list = draw_data->CmdLists[n];
        std::memcpy(vtx_dst, cmd_list->VtxBuffer.Data, cmd_list->VtxBuffer.Size * sizeof(ImDrawVert));
        std::memcpy(idx_dst, cmd_list->IdxBuffer.Data, cmd_list->IdxBuffer.Size * sizeof(ImDrawIdx));
        vtx_dst += cmd_list->VtxBuffer.Size;
        idx_dst += cmd_list->IdxBuffer.Size;
    }
    context->Unmap(vb_, 0);
    context->Unmap(ib_, 0);

    {
        D3D11_MAPPED_SUBRESOURCE mapped{};
        if (SUCCEEDED(context->Map(cb_, 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped))) {
            float L = draw_data->DisplayPos.x;
            float R = draw_data->DisplayPos.x + draw_data->DisplaySize.x;
            float T = draw_data->DisplayPos.y;
            float B = draw_data->DisplayPos.y + draw_data->DisplaySize.y;
            float mvp[4][4] = {
                { 2.0f / (R - L),   0.0f,              0.0f, 0.0f },
                { 0.0f,             2.0f / (T - B),    0.0f, 0.0f },
                { 0.0f,             0.0f,              0.5f, 0.0f },
                { (R + L) / (L - R), (T + B) / (B - T), 0.5f, 1.0f },
            };
            std::memcpy(mapped.pData, mvp, sizeof(mvp));
            context->Unmap(cb_, 0);
        }
    }

    D3D11_VIEWPORT vp{};
    vp.Width = draw_data->DisplaySize.x;
    vp.Height = draw_data->DisplaySize.y;
    vp.MaxDepth = 1.0f;

    UINT stride = sizeof(ImDrawVert);
    UINT offset = 0;
    context->OMSetRenderTargets(1, &rtv, nullptr);
    context->RSSetViewports(1, &vp);
    context->IASetInputLayout(input_layout_);
    context->IASetVertexBuffers(0, 1, &vb_, &stride, &offset);
    context->IASetIndexBuffer(ib_, sizeof(ImDrawIdx) == 2 ? DXGI_FORMAT_R16_UINT : DXGI_FORMAT_R32_UINT, 0);
    context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    context->VSSetShader(vs_, nullptr, 0);
    context->VSSetConstantBuffers(0, 1, &cb_);
    context->PSSetShader(ps_, nullptr, 0);
    context->PSSetSamplers(0, 1, &sampler_);
    context->OMSetBlendState(blend_state_, nullptr, 0xFFFFFFFF);
    context->RSSetState(rast_state_);
    context->OMSetDepthStencilState(ds_state_, 0);

    int global_idx_offset = 0;
    int global_vtx_offset = 0;
    ImVec2 clip_off = draw_data->DisplayPos;
    for (int n = 0; n < draw_data->CmdListsCount; ++n) {
        const ImDrawList* cmd_list = draw_data->CmdLists[n];
        for (int cmd_i = 0; cmd_i < cmd_list->CmdBuffer.Size; ++cmd_i) {
            const ImDrawCmd* pcmd = &cmd_list->CmdBuffer[cmd_i];
            if (pcmd->UserCallback) {
                pcmd->UserCallback(cmd_list, pcmd);
            } else {
                D3D11_RECT r = {
                    static_cast<LONG>(pcmd->ClipRect.x - clip_off.x),
                    static_cast<LONG>(pcmd->ClipRect.y - clip_off.y),
                    static_cast<LONG>(pcmd->ClipRect.z - clip_off.x),
                    static_cast<LONG>(pcmd->ClipRect.w - clip_off.y),
                };
                if (r.right > r.left && r.bottom > r.top) {
                    context->RSSetScissorRects(1, &r);
                    ID3D11ShaderResourceView* srv = reinterpret_cast<ID3D11ShaderResourceView*>(pcmd->GetTexID());
                    context->PSSetShaderResources(0, 1, &srv);
                    context->DrawIndexed(
                        pcmd->ElemCount,
                        pcmd->IdxOffset + global_idx_offset,
                        pcmd->VtxOffset + global_vtx_offset);
                }
            }
        }
        global_idx_offset += cmd_list->IdxBuffer.Size;
        global_vtx_offset += cmd_list->VtxBuffer.Size;
    }
}

} // namespace igt
