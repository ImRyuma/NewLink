// compositor_test: draws layers with the OpenXR runtime's compositor (runtime/compositor.cpp) and compares the NV12
// pictures it makes for the video encoder with the same thing computed here: the colours, the edge compression (which
// the headset undoes with nl_protocol.h's EdgeWarp), a transparent quad and OpenGL's upside down pictures. Needs a GPU.
#include "../runtime/pch.h"

#include "../runtime/compositor.h"

#include <array>
#include <cstdio>
#include <random>

namespace newlink_openxr::log {
void Log(const char*, ...) {}
void ErrorLog(const char* fmt, ...) {
  va_list va;
  va_start(va, fmt);
  std::vprintf(fmt, va);
  va_end(va);
}
}  // namespace newlink_openxr::log

using newlink_openxr::Compositor;
using Color = std::array<float, 4>;   // gamma-encoded RGBA, 0..1

static int failures = 0;
static void Check(const char* what, float error, float limit) {
  std::printf("%s  %-66s off by %.2f at most (%.2f allowed)\n", error <= limit ? "ok  " : "FAIL", what, error, limit);
  if (!(error <= limit)) failures++;
}

static float Luma(const Color& c) { return 0.2126f * c[0] + 0.7152f * c[1] + 0.0722f * c[2]; }
// BT.709, limited range: Y, Cb, Cr.
static std::array<float, 3> Yuv(const Color& c) {
  const float y = Luma(c);
  return {16 + 219 * y, 128 + 224 * (c[2] - y) / 1.8556f, 128 + 224 * (c[0] - y) / 1.5748f};
}

static ComPtr<ID3D11Device> device;
static ComPtr<ID3D11DeviceContext> context;

struct Picture {   // a layer's picture
  int size;
  std::vector<uint8_t> rgba;
  ComPtr<ID3D11ShaderResourceView> srv;
  template <typename F>
  Picture(int n, F color) : size(n), rgba(size_t(n) * n * 4) {
    for (int y = 0; y < n; y++)
      for (int x = 0; x < n; x++) {
        const Color c = color(x, y);
        for (int k = 0; k < 4; k++) rgba[(size_t(y) * n + x) * 4 + k] = uint8_t(c[k] * 255 + 0.5f);
      }
    const CD3D11_TEXTURE2D_DESC desc(DXGI_FORMAT_R8G8B8A8_UNORM_SRGB, n, n, 1, 1);
    const D3D11_SUBRESOURCE_DATA data{rgba.data(), UINT(n) * 4, 0};
    ComPtr<ID3D11Texture2D> texture;
    device->CreateTexture2D(&desc, &data, &texture);
    const CD3D11_SHADER_RESOURCE_VIEW_DESC view(D3D11_SRV_DIMENSION_TEXTURE2DARRAY, desc.Format, 0, 1, 0, 1);
    device->CreateShaderResourceView(texture.Get(), &view, &srv);
  }
  Compositor::Source Source(bool bottom_up = false) const {
    return {srv.Get(), 0, UINT(size), UINT(size), {0, 0, size, size}, bottom_up};
  }
  Color At(int x, int y) const {
    const uint8_t* p = &rgba[(size_t(y) * size + x) * 4];
    return {p[0] / 255.f, p[1] / 255.f, p[2] / 255.f, p[3] / 255.f};
  }
};

struct Nv12 {
  int size;
  std::vector<uint8_t> y, uv;
  float Y(int x, int py) const { return y[size_t(py) * size + x]; }
  float C(int x, int py, int k) const { return uv[size_t(py) * size + x * 2 + k]; }
};

template <typename Draw>
static Nv12 Compose(Compositor& compositor, int size, const nlp::EdgeWarp& warp, float center, Draw draw) {
  CD3D11_TEXTURE2D_DESC desc(DXGI_FORMAT_NV12, size, size, 1, 1, D3D11_BIND_RENDER_TARGET);
  ComPtr<ID3D11Texture2D> texture, read;
  ComPtr<ID3D11RenderTargetView> luma, chroma;
  const CD3D11_RENDER_TARGET_VIEW_DESC ly(D3D11_RTV_DIMENSION_TEXTURE2D, DXGI_FORMAT_R8_UNORM);
  const CD3D11_RENDER_TARGET_VIEW_DESC lc(D3D11_RTV_DIMENSION_TEXTURE2D, DXGI_FORMAT_R8G8_UNORM);
  device->CreateTexture2D(&desc, nullptr, &texture);
  device->CreateRenderTargetView(texture.Get(), &ly, &luma);
  device->CreateRenderTargetView(texture.Get(), &lc, &chroma);
  compositor.BeginEye({luma.Get(), chroma.Get(), UINT(size), warp, center});
  draw();
  compositor.EndEye();
  desc.BindFlags = 0;
  desc.Usage = D3D11_USAGE_STAGING;
  desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
  device->CreateTexture2D(&desc, nullptr, &read);
  context->CopyResource(read.Get(), texture.Get());
  D3D11_MAPPED_SUBRESOURCE m{};
  context->Map(read.Get(), 0, D3D11_MAP_READ, 0, &m);
  Nv12 out{size, std::vector<uint8_t>(size_t(size) * size), std::vector<uint8_t>(size_t(size) * size / 2)};
  const uint8_t* p = static_cast<const uint8_t*>(m.pData);
  for (int y = 0; y < size; y++) std::memcpy(&out.y[size_t(y) * size], p + size_t(y) * m.RowPitch, size);
  for (int y = 0; y < size / 2; y++) std::memcpy(&out.uv[size_t(y) * size], p + size_t(size + y) * m.RowPitch, size);
  context->Unmap(read.Get(), 0);
  return out;
}

// The largest differences between a picture and what it should be: expected(x, y) is the colour of its pixel x, y.
template <typename F>
static void Compare(const char* what, const Nv12& got, F expected, float limit) {
  float luma = 0, chroma = 0;
  for (int y = 0; y < got.size; y++)
    for (int x = 0; x < got.size; x++) luma = std::max(luma, std::abs(got.Y(x, y) - Yuv(expected(x, y))[0]));
  for (int y = 0; y < got.size; y += 2)
    for (int x = 0; x < got.size; x += 2)
      for (int k = 0; k < 2; k++) {
        const float c = (Yuv(expected(x, y))[1 + k] + Yuv(expected(x + 1, y))[1 + k] + Yuv(expected(x, y + 1))[1 + k] +
                         Yuv(expected(x + 1, y + 1))[1 + k]) / 4;
        chroma = std::max(chroma, std::abs(got.C(x / 2, y / 2, k) - c));
      }
  Check((std::string(what) + ": brightness").c_str(), luma, limit);
  Check((std::string(what) + ": colour").c_str(), chroma, limit);
}

int main() {
  D3D_FEATURE_LEVEL level = D3D_FEATURE_LEVEL_11_1;
  Compositor compositor;
  if (FAILED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0, &level, 1, D3D11_SDK_VERSION, &device, nullptr,
                               &context)) || !compositor.Init(device.Get(), context.Get())) {
    std::printf("FAIL  no GPU\n");
    return 1;
  }
  std::mt19937 random(1);
  std::uniform_real_distribution<float> any(0, 1);
  const auto opaque = Compositor::Alpha::Opaque;
  const nlp::EdgeWarp none;

  // The encoded picture has the game picture's size: every pixel is its own.
  const Picture noise(256, [&](int, int) { return Color{any(random), any(random), any(random), 0.5f}; });
  Compare("a picture as it is", Compose(compositor, 256, none, 0.5f, [&] { compositor.DrawFullscreen(noise.Source(), opaque); }),
          [&](int x, int y) { return noise.At(x, y); }, 1);
  Compare("upside down (OpenGL)", Compose(compositor, 256, none, 0.5f, [&] { compositor.DrawFullscreen(noise.Source(true), opaque); }),
          [&](int x, int y) { return noise.At(x, 255 - y); }, 1);
  Compare("nothing drawn", Compose(compositor, 256, none, 0.5f, [] {}), [](int, int) { return Color{0, 0, 0, 1}; }, 0);

  // A transparent quad over it, 1 m ahead: it covers the middle half (90 degrees of view).
  const Picture plain(256, [](int, int) { return Color{0.2f, 0.4f, 0.6f, 1}; });
  const Picture glass(64, [](int x, int) { return Color{1, x < 32 ? 0.f : 1.f, 0, 0.5f}; });
  const DirectX::XMMATRIX ahead = DirectX::XMMatrixTranslation(0, 0, -1) *
                                  xr::math::ComposeProjectionMatrix({-0.785398f, 0.785398f, 0.785398f, -0.785398f}, {0.05f, 1000.f});
  Compare("a transparent quad", Compose(compositor, 256, none, 0.5f, [&] {
            compositor.DrawFullscreen(plain.Source(), opaque);
            compositor.DrawQuad(glass.Source(), Compositor::Alpha::Unpremultiplied, ahead);
          }),
          [&](int x, int y) {
            Color c = plain.At(0, 0);
            if (x < 64 || x >= 192 || y < 64 || y >= 192) return c;
            // The two halves of the quad meet over two of its texels, blended in linear light.
            const float t = std::clamp((x + 0.5f - 64) / 2 - 31.5f, 0.f, 1.f);
            const float green = t <= 0.0031308f ? t * 12.92f : 1.055f * std::pow(t, 1 / 2.4f) - 0.055f;
            return Color{(c[0] + 1) / 2, (c[1] + green) / 2, c[2] / 2, 1};
          }, 1.6f);

  // Edge compression, 640 to 480 pixels: the middle is the game's, pixel for pixel, and the borders are where the headset
  // looks for them.
  const float r = 0.75f, edge = 0.25f;
  const nlp::EdgeWarp warp = nlp::EdgeWarp::Make(nlp::EdgeWarp::CenterForOneToOne(edge, r), edge, r);
  const float center = warp.Align(0.5f, 640);
  const auto place = [&](int i) { return warp.Inverse((i + 0.5f) / 480, center); };   // where an encoded pixel looks, 0..1
  const Picture ramp(640, [](int x, int y) { return Color{x / 639.f, y / 639.f, 0.5f, 1}; });
  Compare("edge compression", Compose(compositor, 480, warp, center, [&] { compositor.DrawFullscreen(ramp.Source(), opaque); }),
          [&](int x, int y) {
            const auto at = [&](int i) { return std::clamp((place(i) * 640 - 0.5f) / 639, 0.f, 1.f); };
            return Color{at(x), at(y), 0.5f, 1};
          }, 1.2f);
  const Picture fine(640, [&](int, int) { return Color{any(random), any(random), any(random), 1}; });
  const Nv12 warped = Compose(compositor, 480, warp, center, [&] { compositor.DrawFullscreen(fine.Source(), opaque); });
  const int first = int(std::ceil(warp.Forward(center - warp.h, center) * 480)) + 1;
  const int last = int(warp.Forward(center + warp.h, center) * 480) - 1;
  const int shift = int(std::lround(place(240) * 640 - 0.5f)) - 240;
  float error = 0;
  for (int y = first; y < last; y++)
    for (int x = first; x < last; x++)
      error = std::max(error, std::abs(warped.Y(x, y) - Yuv(fine.At(x + shift, y + shift))[0]));
  Check(("its middle, " + std::to_string(last - first) + " pixels wide, is untouched").c_str(), error, 1);

  std::printf(failures ? "%d FAILED\n" : "all passed\n", failures);
  return failures ? 1 : 0;
}
