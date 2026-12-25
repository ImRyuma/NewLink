// xr_tester: a small OpenXR test scene for NewLink's runtime (and any other: it goes through the OpenXR loader).
// Shows each controller as the PICO 4 render model of the SteamVR driver, placed where SteamVR draws it, to compare
// (else as boxes whose parts follow the inputs: trigger, grip, stick, buttons), with its grip axes (x red, y green,
// z blue) and its aim ray; the tracked hand joints; a yellow dot where the eyes look; a floor grid and an
// orange cube 2 m ahead; and a panel (a quad layer) with every value, placed in front of the head at the start and at
// each click of the left stick. A trigger pulled all the way vibrates its controller. Any key in the console quits.
// Usage: xr_tester.exe [--active] [--models <dir>] [--load <n>] [--tiles <n>]   (needs openxr_loader.dll next to it).
// --load draws a detailed sky around the scene, computed n times per pixel, to load the GPU and the encoder as a game
// does (at 2208 px per eye on an RTX 4070 Laptop: 34 for two thirds of a 90 Hz frame, 50 for all of it). --tiles
// draws it in n pieces, each sent to the GPU by itself: 16 behaves like a game, a single one keeps the streaming's own
// GPU work waiting longer than any game would. It uses NewLink's runtime
// from openxr\newlink-openxr.json next to it (so a double click tests NewLink), the one XR_RUNTIME_JSON names, or with
// --active the PC's active runtime (SteamVR, ...), to compare. The models come from --models, else from the repo's
// stream\driver\resources\rendermodels two folders above the exe (build\stream).
// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <conio.h>
#include <d3d11_1.h>
#include <d3dcompiler.h>
#include <dxgi.h>
#include <DirectXMath.h>
#include <wrl/client.h>

#define XR_NO_PROTOTYPES
#define XR_USE_PLATFORM_WIN32
#define XR_USE_GRAPHICS_API_D3D11
#include "../../third_party/openxr/include/openxr/openxr.h"
#include "../../third_party/openxr/include/openxr/openxr_platform.h"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

using namespace DirectX;
using Microsoft::WRL::ComPtr;

#define CHECK_XR(x) do { XrResult r_ = (x); if (XR_FAILED(r_)) { std::printf("%s failed: %d (line %d)\n", #x, (int)r_, __LINE__); std::exit(1); } } while (0)
#define CHECK_HR(x) do { HRESULT h_ = (x); if (FAILED(h_)) { std::printf("%s failed: 0x%08lx (line %d)\n", #x, (unsigned long)h_, __LINE__); std::exit(1); } } while (0)

#define XR_FUNCS(F) F(xrEnumerateInstanceExtensionProperties) F(xrCreateInstance) F(xrDestroyInstance)                 \
  F(xrGetInstanceProperties) F(xrGetSystem) F(xrGetSystemProperties) F(xrGetD3D11GraphicsRequirementsKHR)              \
  F(xrCreateSession) F(xrDestroySession) F(xrBeginSession) F(xrEndSession) F(xrRequestExitSession) F(xrPollEvent)      \
  F(xrCreateReferenceSpace) F(xrCreateActionSpace) F(xrLocateSpace) F(xrEnumerateViewConfigurationViews)               \
  F(xrEnumerateSwapchainFormats) F(xrCreateSwapchain) F(xrEnumerateSwapchainImages) F(xrAcquireSwapchainImage)         \
  F(xrWaitSwapchainImage) F(xrReleaseSwapchainImage) F(xrWaitFrame) F(xrBeginFrame) F(xrEndFrame) F(xrLocateViews)     \
  F(xrStringToPath) F(xrCreateActionSet) F(xrCreateAction) F(xrSuggestInteractionProfileBindings)                      \
  F(xrAttachSessionActionSets) F(xrSyncActions) F(xrGetActionStateFloat) F(xrGetActionStateBoolean)                    \
  F(xrGetActionStateVector2f) F(xrGetActionStatePose) F(xrApplyHapticFeedback) F(xrCreateHandTrackerEXT)               \
  F(xrLocateHandJointsEXT)
#define DECLARE(name) static PFN_##name name;
XR_FUNCS(DECLARE)

static PFN_xrGetInstanceProcAddr gipa;
static XrInstance instance;

static XrPath Path(const char* s) {
  XrPath p;
  CHECK_XR(xrStringToPath(instance, s, &p));
  return p;
}

// --- Drawing: coloured boxes in the stage space.
struct Item { XMFLOAT4X4 world; XMFLOAT3 color; int mesh = -1; };   // mesh: an index in meshes, or -1 for the cube
static std::vector<Item> items;
static XMMATRIX S(float x, float y, float z) { return XMMatrixScaling(x, y, z); }
static XMMATRIX T(float x, float y, float z) { return XMMatrixTranslation(x, y, z); }
static XMMATRIX PoseM(const XrPosef& p) {
  return XMMatrixRotationQuaternion(XMVectorSet(p.orientation.x, p.orientation.y, p.orientation.z, p.orientation.w)) *
         T(p.position.x, p.position.y, p.position.z);
}
static void Box(FXMMATRIX world, float r, float g, float b) {
  Item i;
  XMStoreFloat4x4(&i.world, world);
  i.color = {r, g, b};
  items.push_back(i);
}

// --- The controller render models of the SteamVR driver: each mesh as position, face normal pairs.
struct Mesh { ComPtr<ID3D11Buffer> vb; UINT count; float shade; };
static std::vector<Mesh> meshes;
static std::vector<int> model[2];   // the meshes of each controller, empty if not found
static float tune[4];               // the driver's hand tuning: x y z in cm, pitch in degrees

// An OBJ file's triangles (polygons as fans), flat shaded; only "v" and "f" lines are read.
static std::vector<XMFLOAT3> LoadObj(const std::string& path) {
  std::vector<XMFLOAT3> v, out;
  FILE* f = std::fopen(path.c_str(), "r");
  if (!f) return out;
  char line[512];
  while (std::fgets(line, sizeof line, f)) {
    if (line[0] == 'v' && line[1] == ' ') {
      XMFLOAT3 p{};
      if (std::sscanf(line + 2, "%f %f %f", &p.x, &p.y, &p.z) == 3) v.push_back(p);
    } else if (line[0] == 'f' && line[1] == ' ') {
      std::vector<int> idx;
      for (char* s = line + 2;;) {   // "f 1/1/1 2/2/2 3/3/3": the position index before each '/'
        char* end;
        const long i = std::strtol(s, &end, 10);
        if (end == s) break;
        idx.push_back(i < 0 ? (int)v.size() + (int)i : (int)i - 1);
        for (s = end; *s && *s != ' '; s++) {}
      }
      bool ok = idx.size() >= 3;
      for (int i : idx) ok = ok && i >= 0 && i < (int)v.size();
      for (size_t k = 1; ok && k + 1 < idx.size(); k++) {
        const XMVECTOR a = XMLoadFloat3(&v[idx[0]]), b = XMLoadFloat3(&v[idx[k]]), c = XMLoadFloat3(&v[idx[k + 1]]);
        XMFLOAT3 n;
        XMStoreFloat3(&n, XMVector3Normalize(XMVector3Cross(b - a, c - a)));
        for (const XMFLOAT3& p : {v[idx[0]], v[idx[k]], v[idx[k + 1]]}) out.push_back(p), out.push_back(n);
      }
    }
  }
  std::fclose(f);
  return out;
}

// The meshes each <name>.json lists. Its mesh components have no static transform (only motions, not shown here).
static void LoadModels(ID3D11Device* device, const std::string& dir) {
  for (int side = 0; side < 2; side++) {
    const std::string name = side ? "newlink_pico4_controller_right" : "newlink_pico4_controller_left";
    const std::string folder = dir + "\\" + name + "\\";
    std::string json;
    if (FILE* f = std::fopen((folder + name + ".json").c_str(), "rb")) {
      char buf[4096];
      for (size_t got; (got = std::fread(buf, 1, sizeof buf, f)) > 0;) json.append(buf, got);
      std::fclose(f);
    }
    for (size_t at = json.find("\"filename\""); at != std::string::npos; at = json.find("\"filename\"", at + 1)) {
      const size_t a = json.find('"', at + 10) + 1, b = json.find('"', a);
      if (a == 0 || b == std::string::npos) break;
      const std::string file = json.substr(a, b - a);
      const std::vector<XMFLOAT3> tris = LoadObj(folder + file);
      if (tris.empty()) continue;
      Mesh m{nullptr, (UINT)(tris.size() / 2), file.find("_body") != std::string::npos ? 0.3f : 0.6f};
      D3D11_BUFFER_DESC bd{(UINT)(tris.size() * sizeof(XMFLOAT3)), D3D11_USAGE_IMMUTABLE, D3D11_BIND_VERTEX_BUFFER};
      D3D11_SUBRESOURCE_DATA sd{tris.data()};
      CHECK_HR(device->CreateBuffer(&bd, &sd, &m.vb));
      model[side].push_back((int)meshes.size());
      meshes.push_back(m);
    }
    std::printf("%s: %s\n", name.c_str(), model[side].empty() ? "not found, boxes instead" : "render model");
  }
}

static const char* kShader = R"(
cbuffer C : register(b0) { row_major float4x4 wvp; row_major float4x4 world; float4 color; };
struct V { float4 pos : SV_Position; float3 n : NORMAL; };
V vs(float3 p : POSITION, float3 n : NORMAL) { V o; o.pos = mul(float4(p, 1), wvp); o.n = mul(float4(n, 0), world).xyz; return o; }
float4 ps(V i) : SV_Target { return float4(color.rgb * (0.55 + 0.45 * saturate(dot(normalize(i.n), normalize(float3(0.3, 1, 0.5))))), 1); }
)";
struct Constants { XMFLOAT4X4 wvp, world; XMFLOAT4 color; };

// --load: value noise in the direction of each pixel, so it turns with the head like a game's scenery. wvp's first row
// holds the eye's tangents (left right up down), color.x the number of times the noise is computed.
static const char* kSkyShader = R"(
cbuffer C : register(b0) { row_major float4x4 wvp; row_major float4x4 world; float4 color; };
struct V { float4 pos : SV_Position; float3 dir : DIRECTION; };
V vs(uint id : SV_VertexID) {
  const float2 uv = float2((id << 1) & 2, id & 2);
  V o;
  o.pos = float4(uv * float2(2, -2) + float2(-1, 1), 0.9999, 1);
  o.dir = mul(float3(lerp(wvp[0].x, wvp[0].y, uv.x), lerp(wvp[0].z, wvp[0].w, uv.y), -1), (float3x3)world);
  return o;
}
float hash(float3 p) { p = frac(p * 0.3183099 + 0.1) * 17; return frac(p.x * p.y * p.z * (p.x + p.y + p.z)); }
float noise(float3 x) {
  const float3 i = floor(x);
  float3 f = frac(x);
  f = f * f * (3 - 2 * f);
  return lerp(lerp(lerp(hash(i), hash(i + float3(1, 0, 0)), f.x), lerp(hash(i + float3(0, 1, 0)), hash(i + float3(1, 1, 0)), f.x), f.y),
              lerp(lerp(hash(i + float3(0, 0, 1)), hash(i + float3(1, 0, 1)), f.x), lerp(hash(i + float3(0, 1, 1)), hash(i + float3(1, 1, 1)), f.x), f.y), f.z);
}
float4 ps(V i) : SV_Target {
  const float3 d = normalize(i.dir);
  float3 c = 0;
  float burn = 0;
  [loop] for (int k = 0; k < (int)color.x; k++) {
    const int octave = k % 7;
    const float n = noise(d * (6 << octave) + k);
    if (k < 21) c += n * pow(0.62, octave) * 0.42 * float3(k < 7, k >= 7 && k < 14, k >= 14);
    burn += n;
  }
  return float4(c * c + burn * 1e-7, 1);
}
)";

// --- Panel text: a 3x5 pixel font, each glyph 5 rows of 3 bits, top to bottom.
static const char* Glyph(char c) {
  static const struct { char c; const char* bits; } kFont[] = {
    {'A', "010101111101101"}, {'B', "110101110101110"}, {'C', "011100100100011"}, {'D', "110101101101110"},
    {'E', "111100110100111"}, {'F', "111100110100100"}, {'G', "011100101101011"}, {'H', "101101111101101"},
    {'I', "111010010010111"}, {'J', "001001001101010"}, {'K', "101101110101101"}, {'L', "100100100100111"},
    {'M', "101111111101101"}, {'N', "110101101101101"}, {'O', "010101101101010"}, {'P', "110101110100100"},
    {'Q', "010101101110011"}, {'R', "110101110101101"}, {'S', "011100010001110"}, {'T', "111010010010010"},
    {'U', "101101101101111"}, {'V', "101101101101010"}, {'W', "101101111111101"}, {'X', "101101010101101"},
    {'Y', "101101010010010"}, {'Z', "111001010100111"}, {'0', "111101101101111"}, {'1', "010110010010111"},
    {'2', "110001010100111"}, {'3', "110001010001110"}, {'4', "101101111001001"}, {'5', "111100110001110"},
    {'6', "011100110101010"}, {'7', "111001010010010"}, {'8', "010101010101010"}, {'9', "010101011001110"},
    {'.', "000000000000010"}, {'-', "000000111000000"}, {':', "000010000010000"}, {'/', "001001010100100"},
  };
  c = (char)toupper((unsigned char)c);
  for (const auto& g : kFont) if (g.c == c) return g.bits;
  return nullptr;
}

struct Panel {
  ID3D11DeviceContext1* ctx;
  ID3D11RenderTargetView* rtv;
  void Rect(int x, int y, int w, int h, float r, float g, float b, float a = 1) {
    const float c[4] = {r, g, b, a};
    const D3D11_RECT rc{x, y, x + w, y + h};
    ctx->ClearView(rtv, c, &rc, 1);
  }
  void Text(int x, int y, const std::string& s, float r, float g, float b, int scale = 3) {
    std::vector<D3D11_RECT> rects;
    for (size_t i = 0; i < s.size(); i++) {
      const char* bits = Glyph(s[i]);
      for (int p = 0; bits && p < 15; p++) {
        if (bits[p] != '1') continue;
        const int px = x + (int)i * 4 * scale + (p % 3) * scale, py = y + (p / 3) * scale;
        rects.push_back({px, py, px + scale, py + scale});
      }
    }
    const float c[4] = {r, g, b, 1};
    if (!rects.empty()) ctx->ClearView(rtv, c, rects.data(), (UINT)rects.size());
  }
  void Bar(int x, int y, float v, bool centred) {   // v in 0..1, or -1..1 from the middle
    Rect(x, y, 180, 16, 0.08f, 0.08f, 0.1f);
    if (centred) {
      const int w = (int)std::lround(std::fabs(v) * 90);
      Rect(v < 0 ? x + 90 - w : x + 90, y, w, 16, 0.2f, 0.5f, 1.0f);
      Rect(x + 89, y, 2, 16, 0.6f, 0.6f, 0.6f);
    } else {
      Rect(x, y, (int)std::lround(std::fmin(std::fmax(v, 0.f), 1.f) * 180), 16, 0.9f, 0.3f, 0.1f);
    }
  }
  void Light(int x, int y, bool on) { Rect(x, y, 40, 16, on ? 0.1f : 0.08f, on ? 0.9f : 0.08f, on ? 0.2f : 0.1f); }
};

struct Swapchain {
  XrSwapchain handle;
  int32_t width, height;
  std::vector<ComPtr<ID3D11RenderTargetView>> rtvs;
};

static Swapchain MakeSwapchain(XrSession session, ID3D11Device* device, int64_t format, int32_t w, int32_t h) {
  XrSwapchainCreateInfo ci{XR_TYPE_SWAPCHAIN_CREATE_INFO};
  ci.usageFlags = XR_SWAPCHAIN_USAGE_COLOR_ATTACHMENT_BIT | XR_SWAPCHAIN_USAGE_SAMPLED_BIT;
  ci.format = format;
  ci.sampleCount = 1;
  ci.width = w;
  ci.height = h;
  ci.faceCount = ci.arraySize = ci.mipCount = 1;
  Swapchain sc{XR_NULL_HANDLE, w, h};
  CHECK_XR(xrCreateSwapchain(session, &ci, &sc.handle));
  uint32_t n = 0;
  CHECK_XR(xrEnumerateSwapchainImages(sc.handle, 0, &n, nullptr));
  std::vector<XrSwapchainImageD3D11KHR> images(n, {XR_TYPE_SWAPCHAIN_IMAGE_D3D11_KHR});
  CHECK_XR(xrEnumerateSwapchainImages(sc.handle, n, &n, reinterpret_cast<XrSwapchainImageBaseHeader*>(images.data())));
  for (const auto& image : images) {
    D3D11_RENDER_TARGET_VIEW_DESC rd{};
    rd.Format = (DXGI_FORMAT)format;
    rd.ViewDimension = D3D11_RTV_DIMENSION_TEXTURE2D;
    ComPtr<ID3D11RenderTargetView> rtv;
    CHECK_HR(device->CreateRenderTargetView(image.texture, &rd, &rtv));
    sc.rtvs.push_back(rtv);
  }
  return sc;
}

static ID3D11RenderTargetView* Acquire(const Swapchain& sc) {
  uint32_t index;
  CHECK_XR(xrAcquireSwapchainImage(sc.handle, nullptr, &index));
  XrSwapchainImageWaitInfo wi{XR_TYPE_SWAPCHAIN_IMAGE_WAIT_INFO};
  wi.timeout = XR_INFINITE_DURATION;
  CHECK_XR(xrWaitSwapchainImage(sc.handle, &wi));
  return sc.rtvs[index].Get();
}

static void Release(const Swapchain& sc) { CHECK_XR(xrReleaseSwapchainImage(sc.handle, nullptr)); }

static bool Valid(XrSpaceLocationFlags f) {
  return (f & XR_SPACE_LOCATION_ORIENTATION_VALID_BIT) && (f & XR_SPACE_LOCATION_POSITION_VALID_BIT);
}

// What one controller reports.
struct Hand {
  float trigger = 0, squeeze = 0, stickX = 0, stickY = 0;
  bool button1 = false, button2 = false, stickClick = false, triggerTouch = false, stickTouch = false, menu = false;
  bool tracked = false, jointsActive = false, wasFull = false;
  XrPosef grip{}, aim{};
  bool aimValid = false;
};

// The controller model, in its grip space: x right, y up, -z ahead. inner is +1 for the left controller (its inside
// faces +x), -1 for the right one.
static void DrawController(const Hand& h, int side) {
  const XMMATRIX grip = PoseM(h.grip);
  const float inner = side == 0 ? 1.f : -1.f;
  // Axes of the grip pose.
  Box(S(0.06f, 0.003f, 0.003f) * T(0.03f, 0, 0) * grip, 1, 0.1f, 0.1f);
  Box(S(0.003f, 0.06f, 0.003f) * T(0, 0.03f, 0) * grip, 0.1f, 1, 0.1f);
  Box(S(0.003f, 0.003f, 0.06f) * T(0, 0, 0.03f) * grip, 0.1f, 0.3f, 1);
  if (!model[side].empty()) {
    // The driver's device pose, where SteamVR draws this model (GripToTouchPose in stream/driver/server.cpp), from a
    // Touch controller's grip pose, which NLXR gives (PicoGripToTouch in stream/desktop/headset_feedback.h): moved by
    // (-0.5, -0.5, 0) cm (x mirrored on the right), turned -15 degrees about x, 11 cm back along z, then the hand
    // tuning of %LOCALAPPDATA%\NewLink\controller-offset.txt (x mirrored, then pitch).
    const XMMATRIX device = XMMatrixRotationX(XMConvertToRadians(tune[3])) *
                            T(-inner * tune[0] / 100, tune[1] / 100, tune[2] / 100) * T(0, 0, -0.11f) *
                            XMMatrixRotationX(XMConvertToRadians(-15)) * T(-0.005f * inner, -0.005f, 0) * grip;
    for (int m : model[side]) {
      Box(device, meshes[m].shade, meshes[m].shade, meshes[m].shade + 0.03f);
      items.back().mesh = m;
    }
    return;
  }
  Box(S(0.035f, 0.04f, 0.11f) * T(0, 0, 0.01f) * grip, 0.25f, 0.25f, 0.27f);                // handle
  Box(S(0.07f, 0.025f, 0.065f) * T(0, 0.025f, -0.065f) * grip, 0.3f, 0.3f, 0.33f);           // head
  // Stick: moves with the stick, red when clicked, yellow when touched.
  const float sr = h.stickClick || h.stickTouch ? 1.f : 0.8f, sg = h.stickClick ? 0.1f : h.stickTouch ? 0.9f : 0.8f,
              sb = h.stickClick || h.stickTouch ? 0.1f : 0.8f;
  Box(S(0.016f, 0.012f, 0.016f) * T(-inner * 0.014f + h.stickX * 0.01f, 0.044f, -0.065f - h.stickY * 0.01f) * grip,
      sr, sg, sb);
  // Buttons (X/Y on the left, A/B on the right): pushed down and green while pressed.
  const bool buttons[2] = {h.button1, h.button2};
  for (int b = 0; b < 2; b++) {
    const float height = buttons[b] ? 0.003f : 0.009f;
    Box(S(0.012f, height, 0.012f) * T(inner * 0.016f, 0.0375f + height / 2, b ? -0.082f : -0.052f) * grip,
        buttons[b] ? 0.1f : 0.6f, buttons[b] ? 0.9f : 0.6f, buttons[b] ? 0.2f : 0.6f);
  }
  if (side == 0) {   // menu
    Box(S(0.008f, h.menu ? 0.003f : 0.006f, 0.008f) * T(0, 0.039f, -0.04f) * grip, h.menu ? 0.1f : 0.5f,
        h.menu ? 0.9f : 0.5f, h.menu ? 0.2f : 0.5f);
  }
  // Trigger: swings back and turns red as it is pulled, orange while only touched.
  const bool touchedOnly = h.triggerTouch && h.trigger < 0.05f;
  Box(S(0.014f, 0.035f, 0.014f) * T(0, -0.0175f, 0) * XMMatrixRotationX(-h.trigger * 0.6f) * T(0, -0.012f, -0.075f) *
      grip, 0.5f + 0.5f * h.trigger, touchedOnly ? 0.5f : 0.5f * (1 - h.trigger), touchedOnly ? 0.1f : 0.5f * (1 - h.trigger));
  // Grip button on the inside: moves in and turns green as it is squeezed.
  Box(S(0.008f, 0.04f, 0.05f) * T(inner * (0.0215f - h.squeeze * 0.006f), -0.005f, -0.01f) * grip,
      0.5f * (1 - h.squeeze), 0.5f + 0.5f * h.squeeze, 0.5f * (1 - h.squeeze));
}

int main(int argc, char** argv) {
  setvbuf(stdout, nullptr, _IONBF, 0);
  bool activeRuntime = false;
  int load = 0, tiles = 1;
  std::string models;
  for (int i = 1; i < argc; i++) {
    if (!std::strcmp(argv[i], "--active")) activeRuntime = true;
    else if (!std::strcmp(argv[i], "--models") && i + 1 < argc) models = argv[++i];
    else if (!std::strcmp(argv[i], "--load") && i + 1 < argc) load = std::atoi(argv[++i]);
    else if (!std::strcmp(argv[i], "--tiles") && i + 1 < argc) tiles = std::max(1, std::atoi(argv[++i]));
  }
  if (models.empty()) {
    char exe[MAX_PATH];
    GetModuleFileNameA(nullptr, exe, MAX_PATH);
    models = exe;
    models = models.substr(0, models.find_last_of('\\') + 1) + "..\\..\\stream\\driver\\resources\\rendermodels";
  }
  if (const char* local = std::getenv("LOCALAPPDATA")) {
    if (FILE* f = std::fopen((std::string(local) + "\\NewLink\\controller-offset.txt").c_str(), "r")) {
      if (std::fscanf(f, "%f %f %f %f", &tune[0], &tune[1], &tune[2], &tune[3]) != 4) std::memset(tune, 0, sizeof tune);
      std::fclose(f);
      std::printf("driver hand tuning: %.2f %.2f %.2f cm, %.2f degrees\n", tune[0], tune[1], tune[2], tune[3]);
    }
  }
  wchar_t json[MAX_PATH];
  if (!activeRuntime && !GetEnvironmentVariableW(L"XR_RUNTIME_JSON", nullptr, 0)) {
    GetModuleFileNameW(nullptr, json, MAX_PATH);
    std::wstring path(json);
    path = path.substr(0, path.find_last_of(L'\\') + 1) + L"openxr\\newlink-openxr.json";
    if (GetFileAttributesW(path.c_str()) != INVALID_FILE_ATTRIBUTES) SetEnvironmentVariableW(L"XR_RUNTIME_JSON", path.c_str());
  }
  if (activeRuntime) SetEnvironmentVariableW(L"XR_RUNTIME_JSON", nullptr);
  HMODULE loader = LoadLibraryW(L"openxr_loader.dll");
  if (!loader) { std::printf("openxr_loader.dll not found next to xr_tester.exe\n"); return 1; }
  gipa = reinterpret_cast<PFN_xrGetInstanceProcAddr>(GetProcAddress(loader, "xrGetInstanceProcAddr"));
#define LOAD(name) gipa(instance, #name, reinterpret_cast<PFN_xrVoidFunction*>(&name));
  LOAD(xrEnumerateInstanceExtensionProperties)   // the only two before an instance
  LOAD(xrCreateInstance)

  // --- Instance, with hands and eye gaze when the runtime has them.
  uint32_t n = 0;
  CHECK_XR(xrEnumerateInstanceExtensionProperties(nullptr, 0, &n, nullptr));
  std::vector<XrExtensionProperties> available(n, {XR_TYPE_EXTENSION_PROPERTIES});
  CHECK_XR(xrEnumerateInstanceExtensionProperties(nullptr, n, &n, available.data()));
  auto has = [&](const char* name) {
    for (const auto& e : available) if (!std::strcmp(e.extensionName, name)) return true;
    return false;
  };
  if (!has(XR_KHR_D3D11_ENABLE_EXTENSION_NAME)) { std::printf("the runtime has no Direct3D 11 support\n"); return 1; }
  std::vector<const char*> exts{XR_KHR_D3D11_ENABLE_EXTENSION_NAME};
  const bool hasHands = has(XR_EXT_HAND_TRACKING_EXTENSION_NAME), hasEyes = has(XR_EXT_EYE_GAZE_INTERACTION_EXTENSION_NAME);
  if (hasHands) exts.push_back(XR_EXT_HAND_TRACKING_EXTENSION_NAME);
  if (hasEyes) exts.push_back(XR_EXT_EYE_GAZE_INTERACTION_EXTENSION_NAME);
  XrInstanceCreateInfo ici{XR_TYPE_INSTANCE_CREATE_INFO};
  std::strcpy(ici.applicationInfo.applicationName, "xr_tester");
  ici.applicationInfo.apiVersion = XR_MAKE_VERSION(1, 0, 0);
  ici.enabledExtensionCount = (uint32_t)exts.size();
  ici.enabledExtensionNames = exts.data();
  CHECK_XR(xrCreateInstance(&ici, &instance));
  XR_FUNCS(LOAD)
  XrInstanceProperties ip{XR_TYPE_INSTANCE_PROPERTIES};
  CHECK_XR(xrGetInstanceProperties(instance, &ip));
  std::printf("runtime: %s\n", ip.runtimeName);

  XrSystemGetInfo sgi{XR_TYPE_SYSTEM_GET_INFO};
  sgi.formFactor = XR_FORM_FACTOR_HEAD_MOUNTED_DISPLAY;
  XrSystemId system;
  for (bool said = false;;) {
    const XrResult r = xrGetSystem(instance, &sgi, &system);
    if (r == XR_SUCCESS) break;
    if (r != XR_ERROR_FORM_FACTOR_UNAVAILABLE) CHECK_XR(r);
    if (!said) std::printf("waiting for the headset (any key quits)\n"), said = true;
    if (_kbhit()) return 0;
    Sleep(500);
  }
  XrSystemHandTrackingPropertiesEXT handProps{XR_TYPE_SYSTEM_HAND_TRACKING_PROPERTIES_EXT};
  XrSystemEyeGazeInteractionPropertiesEXT eyeProps{XR_TYPE_SYSTEM_EYE_GAZE_INTERACTION_PROPERTIES_EXT};
  XrSystemProperties sp{XR_TYPE_SYSTEM_PROPERTIES};
  if (hasHands) handProps.next = sp.next, sp.next = &handProps;
  if (hasEyes) eyeProps.next = sp.next, sp.next = &eyeProps;
  CHECK_XR(xrGetSystemProperties(instance, system, &sp));
  const bool useHands = hasHands && handProps.supportsHandTracking, useEyes = hasEyes && eyeProps.supportsEyeGazeInteraction;
  std::printf("headset: %s; hand tracking %s, eye gaze %s\n", sp.systemName, useHands ? "yes" : "no", useEyes ? "yes" : "no");

  // --- Direct3D 11 on the runtime's GPU.
  XrGraphicsRequirementsD3D11KHR req{XR_TYPE_GRAPHICS_REQUIREMENTS_D3D11_KHR};
  CHECK_XR(xrGetD3D11GraphicsRequirementsKHR(instance, system, &req));
  ComPtr<IDXGIFactory1> factory;
  CHECK_HR(CreateDXGIFactory1(IID_PPV_ARGS(&factory)));
  ComPtr<IDXGIAdapter1> adapter;
  for (UINT i = 0; factory->EnumAdapters1(i, &adapter) == S_OK; i++) {
    DXGI_ADAPTER_DESC1 d;
    adapter->GetDesc1(&d);
    if (!std::memcmp(&d.AdapterLuid, &req.adapterLuid, sizeof d.AdapterLuid)) break;
    adapter.Reset();
  }
  ComPtr<ID3D11Device> device;
  ComPtr<ID3D11DeviceContext> context;
  const D3D_FEATURE_LEVEL fl = D3D_FEATURE_LEVEL_11_0;
  CHECK_HR(D3D11CreateDevice(adapter.Get(), adapter ? D3D_DRIVER_TYPE_UNKNOWN : D3D_DRIVER_TYPE_HARDWARE, nullptr, 0,
                             &fl, 1, D3D11_SDK_VERSION, &device, nullptr, &context));
  ComPtr<ID3D11DeviceContext1> ctx;
  CHECK_HR(context.As(&ctx));

  ComPtr<ID3DBlob> vsb, psb;
  CHECK_HR(D3DCompile(kShader, std::strlen(kShader), nullptr, nullptr, nullptr, "vs", "vs_5_0", 0, 0, &vsb, nullptr));
  CHECK_HR(D3DCompile(kShader, std::strlen(kShader), nullptr, nullptr, nullptr, "ps", "ps_5_0", 0, 0, &psb, nullptr));
  ComPtr<ID3D11VertexShader> vs;
  ComPtr<ID3D11PixelShader> ps;
  CHECK_HR(device->CreateVertexShader(vsb->GetBufferPointer(), vsb->GetBufferSize(), nullptr, &vs));
  CHECK_HR(device->CreatePixelShader(psb->GetBufferPointer(), psb->GetBufferSize(), nullptr, &ps));
  ComPtr<ID3D11VertexShader> skyVs;
  ComPtr<ID3D11PixelShader> skyPs;
  if (load > 0) {
    ComPtr<ID3DBlob> v, p;
    CHECK_HR(D3DCompile(kSkyShader, std::strlen(kSkyShader), nullptr, nullptr, nullptr, "vs", "vs_5_0", 0, 0, &v, nullptr));
    CHECK_HR(D3DCompile(kSkyShader, std::strlen(kSkyShader), nullptr, nullptr, nullptr, "ps", "ps_5_0", 0, 0, &p, nullptr));
    CHECK_HR(device->CreateVertexShader(v->GetBufferPointer(), v->GetBufferSize(), nullptr, &skyVs));
    CHECK_HR(device->CreatePixelShader(p->GetBufferPointer(), p->GetBufferSize(), nullptr, &skyPs));
  }
  const D3D11_INPUT_ELEMENT_DESC layout[] = {
      {"POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 0, D3D11_INPUT_PER_VERTEX_DATA, 0},
      {"NORMAL", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 12, D3D11_INPUT_PER_VERTEX_DATA, 0}};
  ComPtr<ID3D11InputLayout> il;
  CHECK_HR(device->CreateInputLayout(layout, 2, vsb->GetBufferPointer(), vsb->GetBufferSize(), &il));
  // Unit cube: 4 vertices per face, with its normal.
  std::vector<XMFLOAT3> verts;
  std::vector<uint16_t> indices;
  for (int axis = 0; axis < 3; axis++) {
    for (float s : {-1.f, 1.f}) {
      float nrm[3] = {0, 0, 0}, u[3] = {0, 0, 0}, v[3] = {0, 0, 0};
      nrm[axis] = s, u[(axis + 1) % 3] = 1, v[(axis + 2) % 3] = 1;
      const uint16_t base = (uint16_t)(verts.size() / 2);
      for (int c = 0; c < 4; c++) {
        const float a = (c == 1 || c == 2) ? 0.5f : -0.5f, b = c >= 2 ? 0.5f : -0.5f;
        verts.push_back({nrm[0] * 0.5f + u[0] * a + v[0] * b, nrm[1] * 0.5f + u[1] * a + v[1] * b,
                         nrm[2] * 0.5f + u[2] * a + v[2] * b});
        verts.push_back({nrm[0], nrm[1], nrm[2]});
      }
      for (int i : {0, 1, 2, 0, 2, 3}) indices.push_back((uint16_t)(base + i));
    }
  }
  D3D11_BUFFER_DESC bd{(UINT)(verts.size() * sizeof(XMFLOAT3)), D3D11_USAGE_IMMUTABLE, D3D11_BIND_VERTEX_BUFFER};
  D3D11_SUBRESOURCE_DATA sd{verts.data()};
  ComPtr<ID3D11Buffer> vb, ib, cb;
  CHECK_HR(device->CreateBuffer(&bd, &sd, &vb));
  bd = {(UINT)(indices.size() * 2), D3D11_USAGE_IMMUTABLE, D3D11_BIND_INDEX_BUFFER};
  sd = {indices.data()};
  CHECK_HR(device->CreateBuffer(&bd, &sd, &ib));
  bd = {sizeof(Constants), D3D11_USAGE_DYNAMIC, D3D11_BIND_CONSTANT_BUFFER, D3D11_CPU_ACCESS_WRITE};
  CHECK_HR(device->CreateBuffer(&bd, nullptr, &cb));
  D3D11_RASTERIZER_DESC rd{D3D11_FILL_SOLID, D3D11_CULL_NONE};
  rd.DepthClipEnable = TRUE;
  ComPtr<ID3D11RasterizerState> rs, scissorRs;
  CHECK_HR(device->CreateRasterizerState(&rd, &rs));
  rd.ScissorEnable = TRUE;
  CHECK_HR(device->CreateRasterizerState(&rd, &scissorRs));
  LoadModels(device.Get(), models);

  // --- Session, spaces, swapchains.
  XrGraphicsBindingD3D11KHR binding{XR_TYPE_GRAPHICS_BINDING_D3D11_KHR};
  binding.device = device.Get();
  XrSessionCreateInfo sci{XR_TYPE_SESSION_CREATE_INFO};
  sci.next = &binding;
  sci.systemId = system;
  XrSession session;
  CHECK_XR(xrCreateSession(instance, &sci, &session));
  XrReferenceSpaceCreateInfo rsci{XR_TYPE_REFERENCE_SPACE_CREATE_INFO};
  rsci.poseInReferenceSpace.orientation.w = 1;
  rsci.referenceSpaceType = XR_REFERENCE_SPACE_TYPE_STAGE;
  XrSpace stage;
  if (XR_FAILED(xrCreateReferenceSpace(session, &rsci, &stage))) {
    rsci.referenceSpaceType = XR_REFERENCE_SPACE_TYPE_LOCAL;   // no stage: the floor is at the head's height
    CHECK_XR(xrCreateReferenceSpace(session, &rsci, &stage));
  }

  CHECK_XR(xrEnumerateSwapchainFormats(session, 0, &n, nullptr));
  std::vector<int64_t> formats(n);
  CHECK_XR(xrEnumerateSwapchainFormats(session, n, &n, formats.data()));
  int64_t format = 0;
  for (int64_t want : {DXGI_FORMAT_R8G8B8A8_UNORM_SRGB, DXGI_FORMAT_B8G8R8A8_UNORM_SRGB, DXGI_FORMAT_R8G8B8A8_UNORM,
                       DXGI_FORMAT_B8G8R8A8_UNORM}) {
    for (int64_t f : formats) if (!format && f == want) format = f;
  }
  if (!format) { std::printf("no 8-bit colour swapchain format\n"); return 1; }
  XrViewConfigurationView vcv[2] = {{XR_TYPE_VIEW_CONFIGURATION_VIEW}, {XR_TYPE_VIEW_CONFIGURATION_VIEW}};
  CHECK_XR(xrEnumerateViewConfigurationViews(instance, system, XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO, 2, &n, vcv));
  Swapchain eyes[2];
  ComPtr<ID3D11DepthStencilView> depth[2];
  for (int e = 0; e < 2; e++) {
    eyes[e] = MakeSwapchain(session, device.Get(), format, (int32_t)vcv[e].recommendedImageRectWidth,
                            (int32_t)vcv[e].recommendedImageRectHeight);
    D3D11_TEXTURE2D_DESC td{vcv[e].recommendedImageRectWidth, vcv[e].recommendedImageRectHeight, 1, 1,
                            DXGI_FORMAT_D32_FLOAT, {1, 0}, D3D11_USAGE_DEFAULT, D3D11_BIND_DEPTH_STENCIL};
    ComPtr<ID3D11Texture2D> tex;
    CHECK_HR(device->CreateTexture2D(&td, nullptr, &tex));
    CHECK_HR(device->CreateDepthStencilView(tex.Get(), nullptr, &depth[e]));
  }
  const Swapchain panel = MakeSwapchain(session, device.Get(), format, 640, 440);
  std::printf("eye pictures %dx%d\n", eyes[0].width, eyes[0].height);

  // --- Actions: Oculus Touch bindings, and the simple controller for runtimes without them.
  XrActionSetCreateInfo asci{XR_TYPE_ACTION_SET_CREATE_INFO};
  std::strcpy(asci.actionSetName, "tester");
  std::strcpy(asci.localizedActionSetName, "Tester");
  XrActionSet set;
  CHECK_XR(xrCreateActionSet(instance, &asci, &set));
  const XrPath hands[2] = {Path("/user/hand/left"), Path("/user/hand/right")};
  auto action = [&](const char* name, XrActionType type, bool perHand = true) {
    XrActionCreateInfo aci{XR_TYPE_ACTION_CREATE_INFO};
    aci.actionType = type;
    std::strcpy(aci.actionName, name);
    std::strcpy(aci.localizedActionName, name);
    aci.countSubactionPaths = perHand ? 2 : 0;
    aci.subactionPaths = perHand ? hands : nullptr;
    XrAction a;
    CHECK_XR(xrCreateAction(set, &aci, &a));
    return a;
  };
  const XrAction aTrigger = action("trigger", XR_ACTION_TYPE_FLOAT_INPUT),
                 aSqueeze = action("squeeze", XR_ACTION_TYPE_FLOAT_INPUT),
                 aStick = action("stick", XR_ACTION_TYPE_VECTOR2F_INPUT),
                 aStickClick = action("stick_click", XR_ACTION_TYPE_BOOLEAN_INPUT),
                 aStickTouch = action("stick_touch", XR_ACTION_TYPE_BOOLEAN_INPUT),
                 aTriggerTouch = action("trigger_touch", XR_ACTION_TYPE_BOOLEAN_INPUT),
                 aButton1 = action("button1", XR_ACTION_TYPE_BOOLEAN_INPUT),
                 aButton2 = action("button2", XR_ACTION_TYPE_BOOLEAN_INPUT),
                 aMenu = action("menu", XR_ACTION_TYPE_BOOLEAN_INPUT),
                 aGrip = action("grip", XR_ACTION_TYPE_POSE_INPUT), aAim = action("aim", XR_ACTION_TYPE_POSE_INPUT),
                 aHaptic = action("haptic", XR_ACTION_TYPE_VIBRATION_OUTPUT);
  auto suggest = [&](const char* profile, const std::vector<std::pair<XrAction, const char*>>& list) {
    std::vector<XrActionSuggestedBinding> b;
    for (const auto& [a, p] : list) b.push_back({a, Path(p)});
    XrInteractionProfileSuggestedBinding sb{XR_TYPE_INTERACTION_PROFILE_SUGGESTED_BINDING};
    sb.interactionProfile = Path(profile);
    sb.countSuggestedBindings = (uint32_t)b.size();
    sb.suggestedBindings = b.data();
    const XrResult r = xrSuggestInteractionProfileBindings(instance, &sb);
    if (XR_FAILED(r)) std::printf("bindings for %s refused: %d\n", profile, (int)r);
  };
  std::vector<std::pair<XrAction, const char*>> touch;
  {
    static std::vector<std::string> paths;
    const XrAction order[] = {aTrigger, aSqueeze, aStick, aStickClick, aStickTouch, aTriggerTouch, aButton1, aButton2,
                              aGrip, aAim, aHaptic};
    for (int side = 0; side < 2; side++) {
      const char* hand = side ? "/user/hand/right" : "/user/hand/left";
      const char* suffix[] = {"/input/trigger/value", "/input/squeeze/value", "/input/thumbstick",
                              "/input/thumbstick/click", "/input/thumbstick/touch", "/input/trigger/touch",
                              side ? "/input/a/click" : "/input/x/click", side ? "/input/b/click" : "/input/y/click",
                              "/input/grip/pose", "/input/aim/pose", "/output/haptic"};
      for (int i = 0; i < 11; i++) paths.push_back(std::string(hand) + suffix[i]);
    }
    paths.push_back("/user/hand/left/input/menu/click");
    for (int side = 0; side < 2; side++)
      for (int i = 0; i < 11; i++) touch.push_back({order[i], paths[side * 11 + i].c_str()});
    touch.push_back({aMenu, paths.back().c_str()});
  }
  suggest("/interaction_profiles/oculus/touch_controller", touch);
  suggest("/interaction_profiles/khr/simple_controller",
          {{aTrigger, "/user/hand/left/input/select/click"}, {aTrigger, "/user/hand/right/input/select/click"},
           {aMenu, "/user/hand/left/input/menu/click"}, {aGrip, "/user/hand/left/input/grip/pose"},
           {aGrip, "/user/hand/right/input/grip/pose"}, {aAim, "/user/hand/left/input/aim/pose"},
           {aAim, "/user/hand/right/input/aim/pose"}, {aHaptic, "/user/hand/left/output/haptic"},
           {aHaptic, "/user/hand/right/output/haptic"}});
  XrAction aGaze = XR_NULL_HANDLE;
  if (useEyes) {
    aGaze = action("gaze", XR_ACTION_TYPE_POSE_INPUT, false);
    suggest("/interaction_profiles/ext/eye_gaze_interaction", {{aGaze, "/user/eyes_ext/input/gaze_ext/pose"}});
  }
  XrSessionActionSetsAttachInfo ai{XR_TYPE_SESSION_ACTION_SETS_ATTACH_INFO};
  ai.countActionSets = 1;
  ai.actionSets = &set;
  CHECK_XR(xrAttachSessionActionSets(session, &ai));
  XrSpace gripSpace[2], aimSpace[2], gazeSpace = XR_NULL_HANDLE;
  for (int side = 0; side < 2; side++) {
    XrActionSpaceCreateInfo spci{XR_TYPE_ACTION_SPACE_CREATE_INFO};
    spci.poseInActionSpace.orientation.w = 1;
    spci.subactionPath = hands[side];
    spci.action = aGrip;
    CHECK_XR(xrCreateActionSpace(session, &spci, &gripSpace[side]));
    spci.action = aAim;
    CHECK_XR(xrCreateActionSpace(session, &spci, &aimSpace[side]));
  }
  if (useEyes) {
    XrActionSpaceCreateInfo spci{XR_TYPE_ACTION_SPACE_CREATE_INFO};
    spci.poseInActionSpace.orientation.w = 1;
    spci.action = aGaze;
    CHECK_XR(xrCreateActionSpace(session, &spci, &gazeSpace));
  }
  XrHandTrackerEXT trackers[2] = {};
  if (useHands) {
    for (int side = 0; side < 2; side++) {
      XrHandTrackerCreateInfoEXT hci{XR_TYPE_HAND_TRACKER_CREATE_INFO_EXT};
      hci.hand = side ? XR_HAND_RIGHT_EXT : XR_HAND_LEFT_EXT;
      hci.handJointSet = XR_HAND_JOINT_SET_DEFAULT_EXT;
      CHECK_XR(xrCreateHandTrackerEXT(session, &hci, &trackers[side]));
    }
  }

  // --- Frame loop.
  std::printf("running; any key in this console quits\n");
  bool running = false, quit = false, exitRequested = false;
  Hand hand[2];
  bool eyesValid = false;
  bool placePanel = true, leftStickWas = false;
  XrPosef panelPose{{0, 0, 0, 1}, {0.3f, 1.3f, -1.0f}};
  int frames = 0, fps = 0;
  ULONGLONG lastSecond = GetTickCount64();
  while (!quit) {
    if (_kbhit() && !exitRequested) {
      _getch();
      if (running) xrRequestExitSession(session), exitRequested = true;
      else quit = true;
    }
    XrEventDataBuffer ev{XR_TYPE_EVENT_DATA_BUFFER};
    while (xrPollEvent(instance, &ev) == XR_SUCCESS) {
      if (ev.type == XR_TYPE_EVENT_DATA_SESSION_STATE_CHANGED) {
        const auto state = reinterpret_cast<XrEventDataSessionStateChanged*>(&ev)->state;
        if (state == XR_SESSION_STATE_READY) {
          XrSessionBeginInfo bi{XR_TYPE_SESSION_BEGIN_INFO};
          bi.primaryViewConfigurationType = XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO;
          CHECK_XR(xrBeginSession(session, &bi));
          running = true;
        } else if (state == XR_SESSION_STATE_STOPPING) {
          CHECK_XR(xrEndSession(session));
          running = false;
        } else if (state == XR_SESSION_STATE_EXITING || state == XR_SESSION_STATE_LOSS_PENDING) {
          quit = true;
        }
      } else if (ev.type == XR_TYPE_EVENT_DATA_INSTANCE_LOSS_PENDING) {
        quit = true;
      }
      ev = {XR_TYPE_EVENT_DATA_BUFFER};
    }
    if (!running) { Sleep(10); continue; }

    XrFrameState fs{XR_TYPE_FRAME_STATE};
    CHECK_XR(xrWaitFrame(session, nullptr, &fs));
    CHECK_XR(xrBeginFrame(session, nullptr));
    const XrTime time = fs.predictedDisplayTime;

    // Inputs.
    const XrActiveActionSet active{set, XR_NULL_PATH};
    XrActionsSyncInfo si{XR_TYPE_ACTIONS_SYNC_INFO};
    si.countActiveActionSets = 1;
    si.activeActionSets = &active;
    xrSyncActions(session, &si);
    for (int side = 0; side < 2; side++) {
      Hand& h = hand[side];
      XrActionStateGetInfo gi{XR_TYPE_ACTION_STATE_GET_INFO};
      gi.subactionPath = hands[side];
      auto f = [&](XrAction a) { gi.action = a; XrActionStateFloat s{XR_TYPE_ACTION_STATE_FLOAT}; xrGetActionStateFloat(session, &gi, &s); return s.currentState; };
      auto b = [&](XrAction a) { gi.action = a; XrActionStateBoolean s{XR_TYPE_ACTION_STATE_BOOLEAN}; xrGetActionStateBoolean(session, &gi, &s); return s.currentState == XR_TRUE; };
      h.trigger = f(aTrigger), h.squeeze = f(aSqueeze);
      gi.action = aStick;
      XrActionStateVector2f v{XR_TYPE_ACTION_STATE_VECTOR2F};
      xrGetActionStateVector2f(session, &gi, &v);
      h.stickX = v.currentState.x, h.stickY = v.currentState.y;
      h.stickClick = b(aStickClick), h.stickTouch = b(aStickTouch), h.triggerTouch = b(aTriggerTouch);
      h.button1 = b(aButton1), h.button2 = b(aButton2), h.menu = side == 0 && b(aMenu);
      XrSpaceLocation loc{XR_TYPE_SPACE_LOCATION};
      xrLocateSpace(gripSpace[side], stage, time, &loc);
      h.tracked = Valid(loc.locationFlags), h.grip = loc.pose;
      loc = {XR_TYPE_SPACE_LOCATION};
      xrLocateSpace(aimSpace[side], stage, time, &loc);
      h.aimValid = Valid(loc.locationFlags), h.aim = loc.pose;
      // A trigger pulled all the way vibrates its controller once.
      const bool full = h.trigger > 0.95f;
      if (full && !h.wasFull) {
        XrHapticVibration vib{XR_TYPE_HAPTIC_VIBRATION};
        vib.duration = 100'000'000;
        vib.frequency = XR_FREQUENCY_UNSPECIFIED;
        vib.amplitude = 0.8f;
        XrHapticActionInfo hai{XR_TYPE_HAPTIC_ACTION_INFO};
        hai.action = aHaptic;
        hai.subactionPath = hands[side];
        xrApplyHapticFeedback(session, &hai, reinterpret_cast<XrHapticBaseHeader*>(&vib));
      }
      h.wasFull = full;
    }

    // The scene, in the stage space.
    items.clear();
    for (int i = -6; i <= 6; i++) {   // floor grid, 0.5 m
      Box(S(0.01f, 0.002f, 6) * T(i * 0.5f, 0, 0), 0.15f, 0.15f, 0.17f);
      Box(S(6, 0.002f, 0.01f) * T(0, 0, i * 0.5f), 0.15f, 0.15f, 0.17f);
    }
    Box(S(0.5f, 0.004f, 0.02f) * T(0.25f, 0.002f, 0), 0.8f, 0.1f, 0.1f);    // +x
    Box(S(0.02f, 0.004f, 0.5f) * T(0, 0.002f, -0.25f), 0.1f, 0.3f, 0.9f);   // -z, ahead
    Box(S(0.2f, 0.2f, 0.2f) * T(0, 1.0f, -2), 1.0f, 0.45f, 0.05f);
    for (int side = 0; side < 2; side++) {
      const Hand& h = hand[side];
      if (h.tracked) DrawController(h, side);
      if (h.aimValid) {
        Box(S(0.003f, 0.003f, 1.5f) * T(0, 0, -0.75f) * PoseM(h.aim), 0.6f + 0.4f * h.trigger, 0.6f * (1 - h.trigger),
            0.6f * (1 - h.trigger));
      }
    }
    for (int side = 0; useHands && side < 2; side++) {
      XrHandJointLocationEXT joints[XR_HAND_JOINT_COUNT_EXT];
      XrHandJointLocationsEXT jl{XR_TYPE_HAND_JOINT_LOCATIONS_EXT};
      jl.jointCount = XR_HAND_JOINT_COUNT_EXT;
      jl.jointLocations = joints;
      XrHandJointsLocateInfoEXT li{XR_TYPE_HAND_JOINTS_LOCATE_INFO_EXT};
      li.baseSpace = stage;
      li.time = time;
      hand[side].jointsActive = XR_SUCCEEDED(xrLocateHandJointsEXT(trackers[side], &li, &jl)) && jl.isActive;
      for (int j = 0; hand[side].jointsActive && j < XR_HAND_JOINT_COUNT_EXT; j++) {
        if (!Valid(joints[j].locationFlags)) continue;
        const float d = std::fmax(joints[j].radius * 2, 0.008f);
        const bool tip = j % 5 == 0 && j > 0;
        Box(S(d, d, d) * PoseM(joints[j].pose), tip ? 1.f : side ? 0.9f : 0.1f, tip ? 1.f : side ? 0.2f : 0.8f,
            tip ? 1.f : 0.9f);
      }
    }
    eyesValid = false;
    if (useEyes) {
      XrActionStateGetInfo gi{XR_TYPE_ACTION_STATE_GET_INFO};
      gi.action = aGaze;
      XrActionStatePose gazeState{XR_TYPE_ACTION_STATE_POSE};
      xrGetActionStatePose(session, &gi, &gazeState);
      XrSpaceLocation loc{XR_TYPE_SPACE_LOCATION};
      if (gazeState.isActive && XR_SUCCEEDED(xrLocateSpace(gazeSpace, stage, time, &loc)) && Valid(loc.locationFlags)) {
        eyesValid = true;
        Box(S(0.03f, 0.03f, 0.03f) * T(0, 0, -1.5f) * PoseM(loc.pose), 1, 0.9f, 0.1f);
      }
    }

    std::vector<XrCompositionLayerBaseHeader*> layers;
    XrCompositionLayerProjectionView pv[2] = {{XR_TYPE_COMPOSITION_LAYER_PROJECTION_VIEW},
                                              {XR_TYPE_COMPOSITION_LAYER_PROJECTION_VIEW}};
    XrCompositionLayerProjection proj{XR_TYPE_COMPOSITION_LAYER_PROJECTION};
    XrCompositionLayerQuad quad{XR_TYPE_COMPOSITION_LAYER_QUAD};
    if (fs.shouldRender) {
      XrViewLocateInfo vli{XR_TYPE_VIEW_LOCATE_INFO};
      vli.viewConfigurationType = XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO;
      vli.displayTime = time;
      vli.space = stage;
      XrViewState vs2{XR_TYPE_VIEW_STATE};
      XrView views[2] = {{XR_TYPE_VIEW}, {XR_TYPE_VIEW}};
      CHECK_XR(xrLocateViews(session, &vli, &vs2, 2, &n, views));
      // The panel goes 1 m ahead of the head, a little right and below, facing it: at the start and at each click of
      // the left stick.
      if (hand[0].stickClick && !leftStickWas) placePanel = true;
      leftStickWas = hand[0].stickClick;
      if (placePanel && (vs2.viewStateFlags & XR_VIEW_STATE_POSITION_VALID_BIT) &&
          (vs2.viewStateFlags & XR_VIEW_STATE_ORIENTATION_VALID_BIT)) {
        placePanel = false;
        const XrQuaternionf& q = views[0].pose.orientation;
        const float fx = -2 * (q.x * q.z + q.w * q.y), fz = -(1 - 2 * (q.x * q.x + q.y * q.y));   // forward, flat
        const float yaw = std::atan2(-fx, -fz);
        const XrVector3f& a = views[0].pose.position;
        const XrVector3f& b = views[1].pose.position;
        const float cx = (a.x + b.x) / 2, cy = (a.y + b.y) / 2, cz = (a.z + b.z) / 2;
        // 1 m ahead, 0.25 m right: forward is (-sin yaw, -cos yaw), right is (cos yaw, -sin yaw).
        panelPose.position = {cx - std::sin(yaw) * 1.0f + std::cos(yaw) * 0.25f, cy - 0.15f,
                              cz - std::cos(yaw) * 1.0f - std::sin(yaw) * 0.25f};
        panelPose.orientation = {0, std::sin(yaw / 2), 0, std::cos(yaw / 2)};
      }
      const UINT stride = sizeof(XMFLOAT3) * 2, offset = 0;
      ctx->IASetIndexBuffer(ib.Get(), DXGI_FORMAT_R16_UINT, 0);
      ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
      ctx->IASetInputLayout(il.Get());
      ctx->VSSetShader(vs.Get(), nullptr, 0);
      ctx->PSSetShader(ps.Get(), nullptr, 0);
      ctx->VSSetConstantBuffers(0, 1, cb.GetAddressOf());
      ctx->PSSetConstantBuffers(0, 1, cb.GetAddressOf());
      ctx->RSSetState(rs.Get());
      for (int e = 0; e < 2; e++) {
        ID3D11RenderTargetView* rtv = Acquire(eyes[e]);
        const float clear[4] = {0.02f, 0.02f, 0.03f, 1};
        ctx->ClearRenderTargetView(rtv, clear);
        ctx->ClearDepthStencilView(depth[e].Get(), D3D11_CLEAR_DEPTH, 1, 0);
        ctx->OMSetRenderTargets(1, &rtv, depth[e].Get());
        const D3D11_VIEWPORT vp{0, 0, (float)eyes[e].width, (float)eyes[e].height, 0, 1};
        ctx->RSSetViewports(1, &vp);
        const XrFovf& f = views[e].fov;
        const float zn = 0.05f;
        const XMMATRIX viewProj = XMMatrixInverse(nullptr, PoseM(views[e].pose)) *
                                  XMMatrixPerspectiveOffCenterRH(zn * std::tan(f.angleLeft), zn * std::tan(f.angleRight),
                                                                 zn * std::tan(f.angleDown), zn * std::tan(f.angleUp), zn, 100);
        if (load > 0) {
          D3D11_MAPPED_SUBRESOURCE m;
          CHECK_HR(ctx->Map(cb.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &m));
          Constants* c = static_cast<Constants*>(m.pData);
          c->wvp = {};
          c->wvp._11 = std::tan(f.angleLeft), c->wvp._12 = std::tan(f.angleRight);
          c->wvp._13 = std::tan(f.angleUp), c->wvp._14 = std::tan(f.angleDown);
          XMStoreFloat4x4(&c->world, PoseM(views[e].pose));
          c->color = {(float)load, 0, 0, 0};
          ctx->Unmap(cb.Get(), 0);
          ctx->IASetInputLayout(nullptr);
          ctx->VSSetShader(skyVs.Get(), nullptr, 0);
          ctx->PSSetShader(skyPs.Get(), nullptr, 0);
          ctx->RSSetState(scissorRs.Get());
          for (int t = 0; t < tiles; t++) {
            const D3D11_RECT r{0, eyes[e].height * t / tiles, eyes[e].width, eyes[e].height * (t + 1) / tiles};
            ctx->RSSetScissorRects(1, &r);
            ctx->Draw(3, 0);
            if (tiles > 1) ctx->Flush();
          }
          ctx->RSSetState(rs.Get());
          ctx->IASetInputLayout(il.Get());
          ctx->VSSetShader(vs.Get(), nullptr, 0);
          ctx->PSSetShader(ps.Get(), nullptr, 0);
        }
        for (const Item& it : items) {
          D3D11_MAPPED_SUBRESOURCE m;
          CHECK_HR(ctx->Map(cb.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &m));
          Constants* c = static_cast<Constants*>(m.pData);
          const XMMATRIX world = XMLoadFloat4x4(&it.world);
          XMStoreFloat4x4(&c->wvp, world * viewProj);
          c->world = it.world;
          c->color = {it.color.x, it.color.y, it.color.z, 1};
          ctx->Unmap(cb.Get(), 0);
          ID3D11Buffer* const* buffer = it.mesh < 0 ? vb.GetAddressOf() : meshes[it.mesh].vb.GetAddressOf();
          ctx->IASetVertexBuffers(0, 1, buffer, &stride, &offset);
          if (it.mesh < 0) ctx->DrawIndexed((UINT)indices.size(), 0, 0);
          else ctx->Draw(meshes[it.mesh].count, 0);
        }
        ctx->OMSetRenderTargets(0, nullptr, nullptr);
        Release(eyes[e]);
        pv[e].pose = views[e].pose;
        pv[e].fov = views[e].fov;
        pv[e].subImage.swapchain = eyes[e].handle;
        pv[e].subImage.imageRect = {{0, 0}, {eyes[e].width, eyes[e].height}};
      }
      proj.space = stage;
      proj.viewCount = 2;
      proj.views = pv;
      layers.push_back(reinterpret_cast<XrCompositionLayerBaseHeader*>(&proj));

      // The panel: every value, on a quad layer 1 m ahead of the stage origin, slightly see-through.
      Panel p{ctx.Get(), Acquire(panel)};
      p.Rect(0, 0, 640, 440, 0.02f, 0.03f, 0.08f, 0.85f);
      p.Text(12, 10, "NEWLINK XR TESTER", 1, 1, 1);
      p.Text(12, 32, ip.runtimeName, 0.6f, 0.6f, 0.6f, 2);
      p.Text(220, 54, "LEFT", 0.8f, 0.8f, 0.8f, 2);
      p.Text(430, 54, "RIGHT", 0.8f, 0.8f, 0.8f, 2);
      const char* rows[] = {"TRIGGER", "GRIP", "STICK X", "STICK Y", "X / A", "Y / B", "STICK CLICK", "TRIG TOUCH",
                            "STICK TOUCH", "MENU", "CONTROLLER", "HAND"};
      for (int r = 0; r < 12; r++) {
        const int y = 74 + r * 26;
        p.Text(12, y, rows[r], 0.85f, 0.85f, 0.85f);
        for (int side = 0; side < 2; side++) {
          const Hand& h = hand[side];
          const int x = side ? 430 : 220;
          switch (r) {
          case 0: p.Bar(x, y, h.trigger, false); break;
          case 1: p.Bar(x, y, h.squeeze, false); break;
          case 2: p.Bar(x, y, h.stickX, true); break;
          case 3: p.Bar(x, y, h.stickY, true); break;
          case 4: p.Light(x, y, h.button1); break;
          case 5: p.Light(x, y, h.button2); break;
          case 6: p.Light(x, y, h.stickClick); break;
          case 7: p.Light(x, y, h.triggerTouch); break;
          case 8: p.Light(x, y, h.stickTouch); break;
          case 9: if (!side) p.Light(x, y, h.menu); break;
          case 10: p.Light(x, y, h.tracked); break;
          case 11: if (useHands) p.Light(x, y, h.jointsActive); break;
          }
        }
      }
      p.Text(12, 400, "EYES", 0.85f, 0.85f, 0.85f);
      if (useEyes) p.Light(80, 400, eyesValid);
      p.Text(430, 400, "FPS " + std::to_string(fps), 0.85f, 0.85f, 0.85f);
      Release(panel);
      quad.layerFlags = XR_COMPOSITION_LAYER_BLEND_TEXTURE_SOURCE_ALPHA_BIT;
      quad.space = stage;
      quad.eyeVisibility = XR_EYE_VISIBILITY_BOTH;
      quad.subImage.swapchain = panel.handle;
      quad.subImage.imageRect = {{0, 0}, {640, 440}};
      quad.pose = panelPose;
      quad.size = {0.64f, 0.44f};
      layers.push_back(reinterpret_cast<XrCompositionLayerBaseHeader*>(&quad));
    }
    XrFrameEndInfo fei{XR_TYPE_FRAME_END_INFO};
    fei.displayTime = time;
    fei.environmentBlendMode = XR_ENVIRONMENT_BLEND_MODE_OPAQUE;
    fei.layerCount = (uint32_t)layers.size();
    fei.layers = layers.data();
    CHECK_XR(xrEndFrame(session, &fei));

    frames++;
    if (GetTickCount64() - lastSecond >= 1000) {
      fps = frames, frames = 0, lastSecond += 1000;
      std::printf("%3d fps | L trig %.2f grip %.2f stick %+.2f %+.2f btn %d%d%d | R trig %.2f grip %.2f stick %+.2f %+.2f "
                  "btn %d%d%d | hands %d%d eyes %d\n",
                  fps, hand[0].trigger, hand[0].squeeze, hand[0].stickX, hand[0].stickY, hand[0].button1,
                  hand[0].button2, hand[0].menu, hand[1].trigger, hand[1].squeeze, hand[1].stickX, hand[1].stickY,
                  hand[1].button1, hand[1].button2, hand[1].stickClick, hand[0].jointsActive, hand[1].jointsActive,
                  eyesValid);
    }
  }
  xrDestroySession(session);
  xrDestroyInstance(instance);
  return 0;
}
