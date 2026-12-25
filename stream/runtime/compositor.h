// NewLink OpenXR runtime: draws the frame's layers (projection and quad layers) into the eye pictures handed to the
// server (server_link.h), on the runtime's own D3D11 device. Any colour format the swapchains offer goes in; the eye
// pictures are what the video encoder reads: NV12 (BT.709, limited range, gamma-encoded), at its size, with the
// server's edge compression. One pass does it all, blending included: each layer is drawn on the brightness plane, then
// on the colour plane, which has half the size.
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "pch.h"

namespace newlink_openxr {

    class Compositor {
      public:
        bool Init(ID3D11Device* device, ID3D11DeviceContext* context);
        void Reset();

        // A picture to draw: one array slice of a swapchain image, through a Texture2DArray view of its colour format.
        struct Source {
            ID3D11ShaderResourceView* srv;
            UINT arraySlice;
            UINT width, height;   // of the texture
            D3D11_RECT rect;      // the part shown
            bool bottomUp;        // OpenGL: row 0 is the bottom of the picture (the rect is in those rows too)
        };
        enum class Alpha {
            Opaque,           // the layer covers what is below
            Premultiplied,    // XR_COMPOSITION_LAYER_BLEND_TEXTURE_SOURCE_ALPHA_BIT
            Unpremultiplied,  // ... with XR_COMPOSITION_LAYER_UNPREMULTIPLIED_ALPHA_BIT
        };

        // An eye picture to draw.
        struct Target {
            ID3D11RenderTargetView* luma{nullptr};     // R8_UNORM view of the NV12 texture, size x size
            ID3D11RenderTargetView* chroma{nullptr};   // its R8G8_UNORM view, half that
            UINT size{0};
            nlp::EdgeWarp warp;   // edge compression of the picture (not on: none)
            float warpCenter{0};  // where its sharp zone is, on both axes (nlp::EdgeWarp::Align)
        };

        // Starts an eye picture, black.
        void BeginEye(const Target& target);
        // The source over the whole eye picture (a projection view).
        void DrawFullscreen(const Source& source, Alpha alpha);
        // The source on a quad: worldViewProjection maps the unit quad (x and y in [-0.5, 0.5], z = 0, y up) to clip
        // space (row vectors, DirectXMath convention).
        void DrawQuad(const Source& source, Alpha alpha, DirectX::FXMMATRIX worldViewProjection);
        // Unbinds the eye picture (before its keyed mutex hands it to the server).
        void EndEye();

      private:
        void Draw(const Source& source, Alpha alpha, bool covers, DirectX::FXMMATRIX transform);
        void Clear();

        ComPtr<ID3D11Device> m_device;
        ComPtr<ID3D11DeviceContext> m_context;
        ComPtr<ID3D11VertexShader> m_vs;
        ComPtr<ID3D11PixelShader> m_psLuma, m_psChroma;
        ComPtr<ID3D11Buffer> m_constants;
        ComPtr<ID3D11SamplerState> m_sampler;
        ComPtr<ID3D11BlendState> m_premultipliedBlend;
        ComPtr<ID3D11RasterizerState> m_rasterizer;
        Target m_target;
        bool m_started{false};   // something is drawn on it, or it was cleared
    };

} // namespace newlink_openxr
