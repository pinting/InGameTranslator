#pragma once

#include "config.h"
#include "font_atlas.h"
#include "translate_client.h"

#include <d3d11.h>
#include <cstdint>
#include <vector>

namespace igt {

// Renders classic in-place translated text boxes and status badge in DX11.
class OverlayRendererDX11 {
public:
    explicit OverlayRendererDX11(const Config& cfg);
    ~OverlayRendererDX11();

    OverlayRendererDX11(const OverlayRendererDX11&) = delete;
    OverlayRendererDX11& operator=(const OverlayRendererDX11&) = delete;

    bool Initialize(ID3D11Device* device, ID3D11DeviceContext* context);
    void Shutdown();

    void Render(
        ID3D11DeviceContext* context,
        ID3D11RenderTargetView* rtv,
        uint32_t screen_w,
        uint32_t screen_h,
        const ClientSnapshot& snapshot,
        bool show_overlay);

private:
    struct Vertex {
        float x, y;
        float u, v;
        float r, g, b, a;
    };

    bool CreatePipeline();
    bool CreateFontTexture();
    void AppendQuad(
        std::vector<Vertex>& verts,
        float x0, float y0, float x1, float y1,
        float u0, float v0, float u1, float v1,
        float r, float g, float b, float a,
        uint32_t screen_w, uint32_t screen_h);
    void AppendText(
        std::vector<Vertex>& verts,
        const std::string& text,
        float x, float y,
        float scale,
        float r, float g, float b, float a,
        uint32_t screen_w, uint32_t screen_h);

    Config cfg_;
    FontAtlas font_;
    bool initialized_ = false;

    ID3D11Device* device_ = nullptr;
    ID3D11VertexShader* vs_ = nullptr;
    ID3D11PixelShader* ps_ = nullptr;
    ID3D11InputLayout* input_layout_ = nullptr;
    ID3D11BlendState* blend_state_ = nullptr;
    ID3D11RasterizerState* rast_state_ = nullptr;
    ID3D11DepthStencilState* ds_state_ = nullptr;
    ID3D11SamplerState* sampler_ = nullptr;
    ID3D11ShaderResourceView* font_srv_ = nullptr;
    ID3D11Buffer* vb_ = nullptr;
    size_t vb_capacity_ = 0;
};

} // namespace igt
