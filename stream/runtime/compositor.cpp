// NewLink OpenXR runtime: layer composition (see compositor.h).
// SPDX-License-Identifier: GPL-3.0-or-later
#include "pch.h"

#include "compositor.h"
#include "log.h"

namespace newlink_openxr {

    using namespace newlink_openxr::log;

    namespace {

        // One set of shaders for every layer: a triangle over the whole picture, whose pixels look up where they fall on
        // the layer (a unit quad placed by a matrix, showing a rectangle of one array slice). The lookup goes from the
        // picture to the layer, so edge compression, which bends straight lines, needs nothing more.
        constexpr char kShaders[] = R"(
cbuffer Layer : register(b0) {
    row_major float4x4 toLayer;   // (x, y, 1) in the picture's clip space -> (x, y, 1) / depth on the unit quad
    float4 uvRect;      // u0 v0 u1 v1
    float4 warp;        // nlp::EdgeWarp's h, k, r and edge
    float center;       // the sharp zone's, on both axes
    float pixel;        // a pixel of the encoded picture, the whole picture being 1
    float2 sourcePixel; // a pixel of the layer's picture there
    float slice;
    uint alphaMode;     // 0 opaque, 1 premultiplied, 2 unpremultiplied
    uint warped;        // edge compression is on
    uint spread;        // an encoded pixel can cover several of the layer's
};
Texture2DArray source : register(t0);
SamplerState linearClamp : register(s0);

struct VsOut {
    float4 position : SV_Position;
    float2 uv : TEXCOORD0;
};

VsOut vsMain(uint id : SV_VertexID) {
    VsOut o;
    o.uv = float2((id << 1) & 2, id & 2);
    o.position = float4(o.uv.x * 2 - 1, 1 - o.uv.y * 2, 0, 1);
    return o;
}

float3 encodeSrgb(float3 c) {
    c = saturate(c);
    return c <= 0.0031308 ? c * 12.92 : 1.055 * pow(c, 1.0 / 2.4) - 0.055;
}

// The layer at a point of the eye picture (0..1, from the top left): gamma-encoded, premultiplied.
float4 layerAt(float2 p) {
    const float3 q = mul(float4(p.x * 2 - 1, 1 - p.y * 2, 1, 0), toLayer).xyz;
    const float2 on = q.xy / q.z;   // -0.5..0.5, y up
    float4 c = source.Sample(linearClamp, float3(lerp(uvRect.xy, uvRect.zw, float2(on.x + 0.5, 0.5 - on.y)), slice));
    if (alphaMode == 0) {
        c.a = 1;
    } else if (alphaMode == 1) {
        c.rgb = c.a > 0 ? c.rgb / c.a : 0;   // straight colour, so that the encoding below is right
    }
    c.a = saturate(c.a);
    c.rgb = encodeSrgb(c.rgb) * c.a;   // every swapchain holds linear colour (sRGB views decode on sampling)
    // In front of the eye, no nearer than 5 cm, and on the quad.
    return q.z > 0 && q.z < 20 && all(abs(on) <= 0.5) ? c : 0;
}

// nlp::EdgeWarp::Inverse: the point of the eye picture an encoded one shows.
float2 unwarp(float2 v) {
    const float h = warp.x, k = warp.y, r = warp.z, e = warp.w;
    const float2 G = v * r - (k * h + k * (center - h) * (1 + e) * 0.5);
    const float2 g = abs(G);
    const float2 beyond = max(g - k * h, 0);
    const float2 q = (e * k - k) / (2 * ((G > 0 ? 1 - center : center) - h));
    return center + (G < 0 ? -1 : 1) * (min(g / k, h) + 2 * beyond / (k + sqrt(max(k * k + 4 * q * beyond, 0))));
}

// One pixel of the encoded picture. Where it covers several of the layer's (compressed borders, a layer larger than the
// picture), four samples spread over them; where it covers one, that one, untouched.
float4 pixelAt(float2 uv) {
    if (!spread) {
        return layerAt(uv);
    }
    const float2 p = warped ? unwarp(uv) : uv;
    const float2 covered = warped ? unwarp(uv + pixel / 2) - unwarp(uv - pixel / 2) : pixel;
    const float2 s = max(covered - sourcePixel, 0) / 3;
    if (all(s < sourcePixel * 0.01)) {   // the compressed picture's middle, one for one: four times the same texel
        return layerAt(p);
    }
    return (layerAt(p + s) + layerAt(p - s) + layerAt(p + float2(s.x, -s.y)) + layerAt(p + float2(-s.x, s.y))) / 4;
}

// RGB to BT.709 limited range, times the alpha the blend state expects.
static const float3 kLuma = float3(0.2126, 0.7152, 0.0722);

float4 psLuma(VsOut i) : SV_Target {
    const float4 c = pixelAt(i.uv);
    return float4((16 * c.a + 219 * dot(c.rgb, kLuma)) / 255, 0, 0, c.a);
}

float4 psChroma(VsOut i) : SV_Target {
    const float o = pixel / 2;   // the four pixels that share this colour
    const float4 c = (pixelAt(i.uv + float2(-o, -o)) + pixelAt(i.uv + float2(o, -o)) +
                      pixelAt(i.uv + float2(-o, o)) + pixelAt(i.uv + float2(o, o))) / 4;
    const float y = dot(c.rgb, kLuma);
    return float4((128 * c.a + 224 * float2((c.b - y) / 1.8556, (c.r - y) / 1.5748)) / 255, 0, c.a);
}
)";

        struct LayerConstants {
            DirectX::XMFLOAT4X4 toLayer;
            float uvRect[4];
            float warp[4];
            float center;
            float pixel;
            float sourcePixel[2];
            float slice;
            uint32_t alphaMode;
            uint32_t warped;
            uint32_t spread;
        };
        static_assert(sizeof(LayerConstants) % 16 == 0);

        ComPtr<ID3DBlob> Compile(const char* entry, const char* target) {
            ComPtr<ID3DBlob> code, errors;
            if (FAILED(D3DCompile(kShaders, sizeof(kShaders) - 1, "newlink_compositor", nullptr, nullptr, entry, target,
                                  D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &code, &errors))) {
                ErrorLog("Compositor shader %s: %s\n", entry,
                         errors ? (const char*)errors->GetBufferPointer() : "compile failed");
                return nullptr;
            }
            return code;
        }

    } // namespace

    bool Compositor::Init(ID3D11Device* device, ID3D11DeviceContext* context) {
        Reset();
        const auto vs = Compile("vsMain", "vs_5_0");
        const auto luma = Compile("psLuma", "ps_5_0");
        const auto chroma = Compile("psChroma", "ps_5_0");
        if (!vs || !luma || !chroma ||
            FAILED(device->CreateVertexShader(vs->GetBufferPointer(), vs->GetBufferSize(), nullptr, &m_vs)) ||
            FAILED(device->CreatePixelShader(luma->GetBufferPointer(), luma->GetBufferSize(), nullptr, &m_psLuma)) ||
            FAILED(device->CreatePixelShader(chroma->GetBufferPointer(), chroma->GetBufferSize(), nullptr, &m_psChroma))) {
            return false;
        }

        D3D11_BUFFER_DESC cb{};
        cb.ByteWidth = sizeof(LayerConstants);
        cb.Usage = D3D11_USAGE_DYNAMIC;
        cb.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
        cb.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;

        D3D11_SAMPLER_DESC sd{};
        sd.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
        sd.AddressU = sd.AddressV = sd.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
        sd.MaxAnisotropy = 1;
        sd.MaxLOD = D3D11_FLOAT32_MAX;

        D3D11_BLEND_DESC bd{};
        auto& rt = bd.RenderTarget[0];
        rt.BlendEnable = TRUE;
        rt.SrcBlend = rt.SrcBlendAlpha = D3D11_BLEND_ONE;
        rt.DestBlend = rt.DestBlendAlpha = D3D11_BLEND_INV_SRC_ALPHA;
        rt.BlendOp = rt.BlendOpAlpha = D3D11_BLEND_OP_ADD;
        rt.RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;

        D3D11_RASTERIZER_DESC rd{};
        rd.FillMode = D3D11_FILL_SOLID;
        rd.CullMode = D3D11_CULL_NONE;
        rd.DepthClipEnable = TRUE;

        if (FAILED(device->CreateBuffer(&cb, nullptr, &m_constants)) ||
            FAILED(device->CreateSamplerState(&sd, &m_sampler)) ||
            FAILED(device->CreateBlendState(&bd, &m_premultipliedBlend)) ||
            FAILED(device->CreateRasterizerState(&rd, &m_rasterizer))) {
            ErrorLog("Failed to create the compositor's states\n");
            return false;
        }
        m_device = device;
        m_context = context;
        return true;
    }

    void Compositor::Reset() {
        *this = Compositor{};
    }

    void Compositor::BeginEye(const Target& target) {
        m_target = target;
        m_started = false;
    }

    // Put off until a layer needs it: usually the first one hides the whole picture.
    void Compositor::Clear() {
        const float black[4] = {16 / 255.f, 0, 0, 1}, grey[4] = {128 / 255.f, 128 / 255.f, 0, 1};
        m_context->ClearRenderTargetView(m_target.luma, black);
        m_context->ClearRenderTargetView(m_target.chroma, grey);
        m_started = true;
    }

    void Compositor::EndEye() {
        if (!m_started) {
            Clear();
        }
        m_context->OMSetRenderTargets(0, nullptr, nullptr);
        m_target = {};
    }

    void Compositor::DrawFullscreen(const Source& source, Alpha alpha) {
        Draw(source, alpha, true, DirectX::XMMatrixScaling(2, 2, 1));   // the unit quad over clip space
    }

    void Compositor::DrawQuad(const Source& source, Alpha alpha, DirectX::FXMMATRIX worldViewProjection) {
        Draw(source, alpha, false, worldViewProjection);
    }

    void Compositor::Draw(const Source& source, Alpha alpha, bool covers, DirectX::FXMMATRIX transform) {
        using namespace DirectX;
        // What takes (x, y, 1) on the quad to clip space (x, y, w), z left out; its inverse goes from the picture to the
        // quad. None: the quad is seen exactly edge-on.
        const XMMATRIX noDepth = XMMatrixSet(1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 0, 1, 0, 0, 1, 0);   // swaps z and w
        XMMATRIX toPicture = XMMatrixMultiply(transform, noDepth);   // columns x y w z
        toPicture.r[2] = toPicture.r[3];
        toPicture.r[3] = g_XMIdentityR3;
        for (int row = 0; row < 3; row++) {
            toPicture.r[row] = XMVectorSetW(toPicture.r[row], 0);
        }
        XMVECTOR determinant;
        const XMMATRIX toLayer = XMMatrixInverse(&determinant, toPicture);
        if (std::abs(XMVectorGetX(determinant)) < 1e-9f) {
            return;
        }

        D3D11_MAPPED_SUBRESOURCE mapped;
        if (!source.srv || FAILED(m_context->Map(m_constants.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped))) {
            return;
        }
        LayerConstants c{};
        XMStoreFloat4x4(&c.toLayer, toLayer);
        const nlp::EdgeWarp& warp = m_target.warp;
        c.warp[0] = warp.h;
        c.warp[1] = warp.k;
        c.warp[2] = warp.r;
        c.warp[3] = warp.edge;
        c.center = m_target.warpCenter;
        c.pixel = 1.f / m_target.size;
        // A quad's own density is not looked at: its pixels count as the picture's.
        const float sourceWidth = covers ? float(source.rect.right - source.rect.left) : m_target.size / warp.r;
        const float sourceHeight = covers ? float(source.rect.bottom - source.rect.top) : m_target.size / warp.r;
        c.sourcePixel[0] = 1 / sourceWidth;
        c.sourcePixel[1] = 1 / sourceHeight;
        c.warped = warp.on;
        c.spread = warp.on || sourceWidth > m_target.size || sourceHeight > m_target.size;
        c.uvRect[0] = float(source.rect.left) / source.width;
        c.uvRect[1] = float(source.rect.top) / source.height;
        c.uvRect[2] = float(source.rect.right) / source.width;
        c.uvRect[3] = float(source.rect.bottom) / source.height;
        if (source.bottomUp) {
            std::swap(c.uvRect[1], c.uvRect[3]);
        }
        c.slice = float(source.arraySlice);
        c.alphaMode = uint32_t(alpha);
        std::memcpy(mapped.pData, &c, sizeof c);
        m_context->Unmap(m_constants.Get(), 0);

        // Every draw sets all the state it uses: the context is the runtime's own.
        const bool blend = !covers || alpha != Alpha::Opaque;
        if (blend && !m_started) {
            Clear();
        }
        m_started = true;
        m_context->OMSetBlendState(blend ? m_premultipliedBlend.Get() : nullptr, nullptr, 0xffffffff);
        m_context->OMSetDepthStencilState(nullptr, 0);
        m_context->RSSetState(m_rasterizer.Get());
        m_context->IASetInputLayout(nullptr);
        m_context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        m_context->VSSetShader(m_vs.Get(), nullptr, 0);
        m_context->PSSetConstantBuffers(0, 1, m_constants.GetAddressOf());
        m_context->PSSetShaderResources(0, 1, &source.srv);
        m_context->PSSetSamplers(0, 1, m_sampler.GetAddressOf());
        for (const bool luma : {true, false}) {
            const float size = float(luma ? m_target.size : m_target.size / 2);
            const D3D11_VIEWPORT viewport{0, 0, size, size, 0, 1};
            m_context->OMSetRenderTargets(1, luma ? &m_target.luma : &m_target.chroma, nullptr);
            m_context->RSSetViewports(1, &viewport);
            m_context->PSSetShader(luma ? m_psLuma.Get() : m_psChroma.Get(), nullptr, 0);
            m_context->Draw(3, 0);
        }

        // Unbind the source: the application's next write to it must not find it bound here.
        ID3D11ShaderResourceView* none = nullptr;
        m_context->PSSetShaderResources(0, 1, &none);
    }

} // namespace newlink_openxr
