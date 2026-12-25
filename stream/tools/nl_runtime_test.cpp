// Self-check of NewLink's OpenXR runtime handoff (src/nl_runtime.h, runtime/server_link.cpp), no headset needed:
//   1. Seq: a reader never sees a half-written value while a writer thread hammers it.
//   2. PickSlot skips the slot the server holds.
//   3. End to end: this program plays the server (shared memory, headset description, tracking), loads
//      newlink-openxr.dll like the OpenXR loader would, runs a D3D11 session that clears the left eye red and the
//      right eye green, then takes the picture through the keyed mutexes like newlink_desktop --runtime and checks the
//      pixels, the head pose and its time. While it holds that slot, the runtime must keep going on the other slots.
// Usage: nl_runtime_test.exe [path of newlink-openxr.dll]   (default: openxr\newlink-openxr.dll next to the exe)
//        nl_runtime_test.exe --serve <seconds> [left.bmp]   a fake headset for a real OpenXR app instead (see Serve)
// Run it with no newlink_desktop --runtime running (both would own the shared memory).
// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <d3d11_1.h>
#include <timeapi.h>
#include <dxgi.h>
#include <wrl/client.h>

#define XR_USE_PLATFORM_WIN32
#define XR_USE_GRAPHICS_API_D3D11
#include "../../third_party/openxr/include/openxr/openxr.h"
#include "../../third_party/openxr/include/openxr/openxr_platform.h"
#include "../../third_party/openxr/include/openxr/openxr_loader_negotiation.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <string>
#include <thread>
#include <vector>

#include "../src/nl_runtime.h"

using Microsoft::WRL::ComPtr;

static int g_failures = 0;
#define CHECK(c)                                                         \
  do {                                                                   \
    if (!(c)) { std::printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #c); g_failures++; } \
  } while (0)
#define XR(c)                                                                       \
  do {                                                                              \
    XrResult r_ = (c);                                                              \
    if (XR_FAILED(r_)) { std::printf("FAIL %s -> %d\n", #c, int(r_)); return 1; }  \
  } while (0)

static void TestSeq() {
  struct Big { uint32_t v[64]; };
  static nlr::Seq<Big> seq;
  std::atomic<bool> stop{false};
  std::thread w([&] {
    Big b;
    for (uint32_t i = 1; !stop; i++) {
      for (auto& x : b.v) x = i;
      seq.Write(b);
      for (int k = 0; k < 100; k++) YieldProcessor();   // a breath between writes, or no read could ever finish
    }
  });
  while (seq.seq.load() == 0) std::this_thread::yield();   // the writer thread has started
  int torn = 0, reads = 0;
  for (int i = 0; i < 200000; i++) {
    Big b;
    if (!seq.Read(&b)) continue;
    reads++;
    for (auto x : b.v) if (x != b.v[0]) { torn++; break; }
  }
  stop = true;
  w.join();
  CHECK(torn == 0);
  CHECK(reads > 0);
}

static void TestPickSlot() {
  CHECK(nlr::PickSlot(2, [](int) { return true; }) == 0);
  CHECK(nlr::PickSlot(2, [](int s) { return s != 0; }) == 1);   // the server holds slot 0
  CHECK(nlr::PickSlot(0, [](int) { return false; }) == -1);
}

// An eye picture (NV12, BT.709, limited range) as RGBA8 pixels.
struct Picture {
  UINT size = 0;
  std::vector<uint32_t> rgba;
  uint32_t At(UINT x, UINT y) const { return size_t(y) * size + x < rgba.size() ? rgba[size_t(y) * size + x] : 0; }
};

static Picture Read(ID3D11Device* dev, ID3D11DeviceContext* ctx, ID3D11Texture2D* tex) {
  Picture p;
  D3D11_TEXTURE2D_DESC d;
  tex->GetDesc(&d);
  d.Usage = D3D11_USAGE_STAGING;
  d.BindFlags = d.MiscFlags = 0;
  d.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
  ComPtr<ID3D11Texture2D> st;
  D3D11_MAPPED_SUBRESOURCE m;
  if (d.Format != DXGI_FORMAT_NV12 || FAILED(dev->CreateTexture2D(&d, nullptr, &st))) return p;
  ctx->CopyResource(st.Get(), tex);
  if (FAILED(ctx->Map(st.Get(), 0, D3D11_MAP_READ, 0, &m))) return p;
  p.size = d.Width;
  p.rgba.resize(size_t(d.Width) * d.Height);
  const uint8_t* luma = static_cast<const uint8_t*>(m.pData);
  const uint8_t* chroma = luma + size_t(m.RowPitch) * d.Height;
  const auto byte = [](float v) { return uint32_t(std::clamp(v, 0.0f, 1.0f) * 255 + 0.5f); };
  for (UINT y = 0; y < d.Height; y++)
    for (UINT x = 0; x < d.Width; x++) {
      const uint8_t* uv = chroma + size_t(y / 2) * m.RowPitch + (x & ~1u);
      const float l = (luma[size_t(y) * m.RowPitch + x] - 16) / 219.0f, b = (uv[0] - 128) / 224.0f, r = (uv[1] - 128) / 224.0f;
      const float red = l + 1.5748f * r, blue = l + 1.8556f * b, green = (l - 0.2126f * red - 0.0722f * blue) / 0.7152f;
      p.rgba[size_t(y) * d.Width + x] = 0xFF000000 | byte(blue) << 16 | byte(green) << 8 | byte(red);
    }
  ctx->Unmap(st.Get(), 0);
  return p;
}

// The same colour, but for what 8-bit NV12 rounds off.
static bool Near(uint32_t a, uint32_t b) {
  for (int shift = 0; shift < 32; shift += 8)
    if (std::abs(int(a >> shift & 255) - int(b >> shift & 255)) > 3) return false;
  return true;
}

// The left eye picture as a 32-bit BMP (to look at what the headset would get).
static void SaveBmp(const Picture& p, const char* path) {
  FILE* f = std::fopen(path, "wb");
  if (!f) return;
  const uint32_t bytes = uint32_t(p.rgba.size() * 4);
  BITMAPFILEHEADER fh{0x4D42, DWORD(sizeof(BITMAPFILEHEADER) + sizeof(BITMAPINFOHEADER) + bytes), 0, 0,
                      DWORD(sizeof(BITMAPFILEHEADER) + sizeof(BITMAPINFOHEADER))};
  BITMAPINFOHEADER ih{sizeof ih, LONG(p.size), -LONG(p.size), 1, 32, BI_RGB};
  std::fwrite(&fh, sizeof fh, 1, f);
  std::fwrite(&ih, sizeof ih, 1, f);
  for (uint32_t c : p.rgba) {   // RGBA -> BGRA
    c = (c & 0xFF00FF00) | (c & 0xFF) << 16 | (c >> 16 & 0xFF);
    std::fwrite(&c, 4, 1, f);
  }
  std::fclose(f);
}

// --serve: a fake headset for a real OpenXR app (stream/tools/build-hello-xr.ps1) started with XR_RUNTIME_JSON.
// Takes its pictures like newlink_desktop --runtime and prints how many arrive and the centre pixel of the left eye.
static int Serve(nlr::Shared* sh, ID3D11Device* dev, ID3D11DeviceContext* ctx, int seconds, const char* bmp) {
  std::printf("fake headset up for %d s: start the OpenXR app now\n", seconds);
  uint64_t last = 0, frames = 0, total = 0;
  uint32_t pixel = 0;
  for (ULONGLONG end = GetTickCount64() + seconds * 1000ull, next = GetTickCount64() + 1000; GetTickCount64() < end;) {
    const uint64_t latest = sh->latest.load();
    if (latest && nlr::LatestFrame(latest) != last) {
      const nlr::Slot& slot = sh->slots[nlr::LatestSlot(latest)];
      ComPtr<ID3D11Texture2D> tex[2];
      ComPtr<IDXGIKeyedMutex> km[2];
      int held = 0;   // both eyes, like runtime_stream.cpp (no texture cache here: a test)
      for (; held < 2; held++)
        if (FAILED(dev->OpenSharedResource(reinterpret_cast<HANDLE>(uintptr_t(slot.texture[held])), IID_PPV_ARGS(&tex[held]))) ||
            FAILED(tex[held].As(&km[held])) || km[held]->AcquireSync(nlr::kKeyReady, 50) != S_OK) break;
      if (held == 2) {
        if (frames % 90 == 0) pixel = Read(dev, ctx, tex[0].Get()).At(slot.size / 2, slot.size / 2);
        if (bmp && total + frames == 180) SaveBmp(Read(dev, ctx, tex[0].Get()), bmp);
        frames++;
      }
      for (int e = 0; e < held; e++) km[e]->ReleaseSync(held == 2 ? nlr::kKeyFree : nlr::kKeyReady);
      last = nlr::LatestFrame(latest);
    } else {
      Sleep(1);
    }
    if (GetTickCount64() >= next) {
      std::printf("%llu frames/s, game pid %u, left eye centre 0x%08X\n", frames, sh->client_pid.load(), pixel);
      total += frames;
      frames = 0;
      next += 1000;
    }
  }
  std::printf("%llu frames in total\n", total);
  return total ? 0 : 1;
}

static int TestEndToEnd(const std::wstring& dll, int serve_seconds, const char* bmp = nullptr) {
  // --- The server's side.
  HANDLE map = CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE, 0, sizeof(nlr::Shared), nlr::kShmName);
  auto* sh = static_cast<nlr::Shared*>(MapViewOfFile(map, FILE_MAP_ALL_ACCESS, 0, 0, sizeof(nlr::Shared)));
  HANDLE ev = CreateEventW(nullptr, FALSE, FALSE, nlr::kTrackingEvent);
  HANDLE frame_ev = CreateEventW(nullptr, FALSE, FALSE, nlr::kFrameEvent);
  if (!sh || !ev || !frame_ev) { std::printf("FAIL shared memory\n"); return 1; }
  sh->magic = nlr::kMagic;
  sh->version = nlr::kVersion;
  sh->server_pid = GetCurrentProcessId();
  sh->server_alive = GetTickCount64();

  ComPtr<ID3D11Device> sdev;
  ComPtr<ID3D11DeviceContext> sctx;
  if (FAILED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0, nullptr, 0, D3D11_SDK_VERSION, &sdev,
                               nullptr, &sctx))) { std::printf("SKIP no D3D11 hardware device\n"); return 0; }
  ComPtr<IDXGIDevice> dxgi;
  ComPtr<IDXGIAdapter> adapter;
  DXGI_ADAPTER_DESC ad{};
  sdev.As(&dxgi);
  dxgi->GetAdapter(&adapter);
  adapter->GetDesc(&ad);

  nlr::Headset h{};
  h.info.magic = nlp::kMagic;
  h.info.refresh_hz = 90;
  for (int e = 0; e < 2; e++) {
    const float f[4] = {-0.8f, 0.8f, 0.8f, -0.8f};
    std::memcpy(h.info.fov[e], f, sizeof f);
    h.info.eye_offset[e][0] = e ? 0.032f : -0.032f;
  }
  std::strcpy(h.info.name, "Test headset");
  h.adapter = ad.AdapterLuid;
  h.width = h.height = h.encode_size = 256;
  sh->headset.Write(h);
  nlp::Tracking t{};
  t.time = 123456789;
  t.head_flags = 3;
  t.head_linear_velocity[0] = t.head_linear_velocity[2] = -0.70710678f;   // 1 m/s to where the head looks
  const float head[7] = {0, 0.38268343f, 0, 0.92387953f, 0.1f, 1.6f, -0.2f};
  std::memcpy(t.head, head, sizeof head);
  for (int side = 0; side < 2; side++) {   // controllers half a metre ahead, at chest height
    const float grip[7] = {0, 0, 0, 1, side ? 0.2f : -0.2f, 1.2f, -0.5f};
    t.hand[side].flags = 3;
    std::memcpy(t.hand[side].pose, grip, sizeof grip);
    std::memcpy(t.hand[side].aim, grip, sizeof grip);
  }
  t.hand[0].grip = 1.0f;   // some input values for an app to show (xr_tester)
  t.hand[1].trigger = 0.75f;
  t.hand[1].stick_x = 0.5f;
  sh->tracking.Write(t);
  sh->connected = 1;
  // Hands (right hand tracked) and eye gaze (30 degrees to the right), sent by the headset only when asked.
  nlp::Hands hands{};
  hands.flags[1] = 1;
  hands.joint_count = nlp::kHandJoints;
  for (uint32_t j = 0; j < nlp::kHandJoints; j++) {
    const float jp[7] = {0, 0, 0, 1, 0.3f, 1.0f + j * 0.01f, -0.3f};
    hands.joints[1][j].flags = 0xF;
    std::memcpy(hands.joints[1][j].pose, jp, sizeof jp);
    hands.joints[1][j].radius = 0.01f;
  }
  sh->hands.Write(hands);
  nlp::Gaze gazeSample{t.time, 1, {0.5f, 0, -0.8660254f}};
  sh->gaze.Write(gazeSample);
  std::atomic<bool> stop{false};
  timeBeginPeriod(1);   // Sleep(11) below is ~16 ms otherwise (Windows 11 timer resolution is per process)
  std::thread beat([&] {   // heartbeat and the headset's 90 Hz tracking
    while (!stop) {
      sh->server_alive = GetTickCount64();
      SetEvent(ev);
      Sleep(11);
    }
  });
  struct Join { std::atomic<bool>& s; std::thread& t; ~Join() { s = true; t.join(); } } join{stop, beat};
  if (serve_seconds > 0) return Serve(sh, sdev.Get(), sctx.Get(), serve_seconds, bmp);

  // --- The game's side, through the runtime like the OpenXR loader.
  HMODULE mod = LoadLibraryW(dll.c_str());
  if (!mod) { std::printf("FAIL cannot load %ls\n", dll.c_str()); return 1; }
  auto negotiate = reinterpret_cast<PFN_xrNegotiateLoaderRuntimeInterface>(GetProcAddress(mod, "xrNegotiateLoaderRuntimeInterface"));
  if (!negotiate) { std::printf("FAIL no xrNegotiateLoaderRuntimeInterface\n"); return 1; }
  XrNegotiateLoaderInfo li{XR_LOADER_INTERFACE_STRUCT_LOADER_INFO, XR_LOADER_INFO_STRUCT_VERSION, sizeof li, 1,
                           XR_CURRENT_LOADER_RUNTIME_VERSION, XR_MAKE_VERSION(1, 0, 0), XR_MAKE_VERSION(1, 0x3ff, 0xfff)};
  XrNegotiateRuntimeRequest rr{XR_LOADER_INTERFACE_STRUCT_RUNTIME_REQUEST, XR_RUNTIME_INFO_STRUCT_VERSION, sizeof rr};
  XR(negotiate(&li, &rr));
  PFN_xrGetInstanceProcAddr gipa = rr.getInstanceProcAddr;

  XrInstance inst = XR_NULL_HANDLE;
#define FN(name) PFN_##name name = nullptr; XR(gipa(inst, #name, reinterpret_cast<PFN_xrVoidFunction*>(&name)))
  FN(xrCreateInstance);
  const char* exts[] = {XR_KHR_D3D11_ENABLE_EXTENSION_NAME, XR_EXT_HAND_TRACKING_EXTENSION_NAME,
                        XR_EXT_EYE_GAZE_INTERACTION_EXTENSION_NAME, XR_EXT_LOCAL_FLOOR_EXTENSION_NAME,
                        XR_KHR_VISIBILITY_MASK_EXTENSION_NAME};
  XrInstanceCreateInfo ici{XR_TYPE_INSTANCE_CREATE_INFO};
  std::strcpy(ici.applicationInfo.applicationName, "nl_runtime_test");
  ici.applicationInfo.apiVersion = XR_MAKE_VERSION(1, 0, 0);
  ici.enabledExtensionCount = 5;
  ici.enabledExtensionNames = exts;
  XR(xrCreateInstance(&ici, &inst));
  FN(xrGetSystem); FN(xrGetD3D11GraphicsRequirementsKHR); FN(xrCreateSession); FN(xrPollEvent); FN(xrBeginSession);
  FN(xrCreateReferenceSpace); FN(xrCreateSwapchain); FN(xrEnumerateSwapchainImages); FN(xrWaitFrame);
  FN(xrBeginFrame); FN(xrEndFrame); FN(xrLocateViews); FN(xrAcquireSwapchainImage); FN(xrWaitSwapchainImage);
  FN(xrReleaseSwapchainImage); FN(xrDestroyInstance); FN(xrCreateHandTrackerEXT); FN(xrLocateHandJointsEXT);
  FN(xrStringToPath); FN(xrCreateActionSet); FN(xrCreateAction); FN(xrSuggestInteractionProfileBindings);
  FN(xrAttachSessionActionSets); FN(xrSyncActions); FN(xrCreateActionSpace); FN(xrLocateSpace);
  FN(xrGetActionStatePose); FN(xrGetVisibilityMaskKHR);
#undef FN

  XrSystemGetInfo sgi{XR_TYPE_SYSTEM_GET_INFO};
  sgi.formFactor = XR_FORM_FACTOR_HEAD_MOUNTED_DISPLAY;
  XrSystemId sys;
  XR(xrGetSystem(inst, &sgi, &sys));
  XrGraphicsRequirementsD3D11KHR req{XR_TYPE_GRAPHICS_REQUIREMENTS_D3D11_KHR};
  XR(xrGetD3D11GraphicsRequirementsKHR(inst, sys, &req));
  CHECK(std::memcmp(&req.adapterLuid, &ad.AdapterLuid, sizeof(LUID)) == 0);

  ComPtr<ID3D11Device> gdev;   // the game's own device
  ComPtr<ID3D11DeviceContext> gctx;
  if (FAILED(D3D11CreateDevice(adapter.Get(), D3D_DRIVER_TYPE_UNKNOWN, nullptr, 0, nullptr, 0, D3D11_SDK_VERSION,
                               &gdev, nullptr, &gctx))) { std::printf("FAIL game device\n"); return 1; }
  ComPtr<ID3D11DeviceContext1> gctx1;
  gctx.As(&gctx1);
  XrGraphicsBindingD3D11KHR gb{XR_TYPE_GRAPHICS_BINDING_D3D11_KHR};
  gb.device = gdev.Get();
  XrSessionCreateInfo sci{XR_TYPE_SESSION_CREATE_INFO, &gb};
  sci.systemId = sys;
  XrSession session;
  XR(xrCreateSession(inst, &sci, &session));

  // No lens mask from the headset: an empty mask, successfully.
  XrVisibilityMaskKHR mask{XR_TYPE_VISIBILITY_MASK_KHR};
  mask.vertexCountOutput = mask.indexCountOutput = 7;
  CHECK(xrGetVisibilityMaskKHR(session, XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO, 1,
                               XR_VISIBILITY_MASK_TYPE_HIDDEN_TRIANGLE_MESH_KHR, &mask) == XR_SUCCESS);
  CHECK(mask.vertexCountOutput == 0 && mask.indexCountOutput == 0);

  bool ready = false;
  for (int i = 0; i < 200 && !ready; i++) {
    XrEventDataBuffer e{XR_TYPE_EVENT_DATA_BUFFER};
    if (xrPollEvent(inst, &e) == XR_SUCCESS && e.type == XR_TYPE_EVENT_DATA_SESSION_STATE_CHANGED)
      ready = reinterpret_cast<XrEventDataSessionStateChanged&>(e).state == XR_SESSION_STATE_READY;
    else Sleep(5);
  }
  CHECK(ready);
  XrSessionBeginInfo sbi{XR_TYPE_SESSION_BEGIN_INFO};
  sbi.primaryViewConfigurationType = XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO;
  XR(xrBeginSession(session, &sbi));
  XrReferenceSpaceCreateInfo rsci{XR_TYPE_REFERENCE_SPACE_CREATE_INFO};
  rsci.referenceSpaceType = XR_REFERENCE_SPACE_TYPE_STAGE;
  rsci.poseInReferenceSpace.orientation.w = 1;
  XrSpace space;
  XR(xrCreateReferenceSpace(session, &rsci, &space));

  // One swapchain, both eyes side by side: exercises the sub-rectangle copy.
  XrSwapchainCreateInfo swci{XR_TYPE_SWAPCHAIN_CREATE_INFO};
  swci.usageFlags = XR_SWAPCHAIN_USAGE_COLOR_ATTACHMENT_BIT;
  swci.format = DXGI_FORMAT_R8G8B8A8_UNORM;
  swci.sampleCount = 1;
  swci.width = 512;
  swci.height = 256;
  swci.faceCount = swci.arraySize = swci.mipCount = 1;
  XrSwapchain sc;
  XR(xrCreateSwapchain(session, &swci, &sc));
  uint32_t n = 0;
  XR(xrEnumerateSwapchainImages(sc, 0, &n, nullptr));
  std::vector<XrSwapchainImageD3D11KHR> imgs(n, {XR_TYPE_SWAPCHAIN_IMAGE_D3D11_KHR});
  XR(xrEnumerateSwapchainImages(sc, n, &n, reinterpret_cast<XrSwapchainImageBaseHeader*>(imgs.data())));

  // newer: the game asks for the views once more after it got those it renders with, and a new tracking sample is there.
  auto frame = [&](bool newer = false) -> int {
    XrFrameState fs{XR_TYPE_FRAME_STATE};
    XR(xrWaitFrame(session, nullptr, &fs));
    XR(xrBeginFrame(session, nullptr));
    XrViewLocateInfo vli{XR_TYPE_VIEW_LOCATE_INFO};
    vli.viewConfigurationType = XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO;
    vli.displayTime = fs.predictedDisplayTime;
    vli.space = space;
    XrViewState vs{XR_TYPE_VIEW_STATE};
    XrView views[2] = {{XR_TYPE_VIEW}, {XR_TYPE_VIEW}};
    uint32_t vc = 0;
    XR(xrLocateViews(session, &vli, &vs, 2, &vc, views));
    if (newer) {
      nlp::Tracking t2 = t;
      t2.time += 11111111;
      t2.head[4] += 0.01f;
      sh->tracking.Write(t2);
      XrView again[2] = {{XR_TYPE_VIEW}, {XR_TYPE_VIEW}};
      XR(xrLocateViews(session, &vli, &vs, 2, &vc, again));
      CHECK(std::memcmp(&again[0].pose, &views[0].pose, sizeof(XrPosef)) != 0);
      sh->tracking.Write(t);
    }
    uint32_t idx;
    XR(xrAcquireSwapchainImage(sc, nullptr, &idx));
    XrSwapchainImageWaitInfo wi{XR_TYPE_SWAPCHAIN_IMAGE_WAIT_INFO};
    wi.timeout = XR_INFINITE_DURATION;
    XR(xrWaitSwapchainImage(sc, &wi));
    D3D11_RENDER_TARGET_VIEW_DESC rd{};
    rd.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    rd.ViewDimension = D3D11_RTV_DIMENSION_TEXTURE2D;
    ComPtr<ID3D11RenderTargetView> rtv;
    if (FAILED(gdev->CreateRenderTargetView(imgs[idx].texture, &rd, &rtv))) { std::printf("FAIL RTV\n"); return 1; }
    const float red[4] = {1, 0, 0, 1}, green[4] = {0, 1, 0, 1};
    const D3D11_RECT right{256, 0, 512, 256};
    gctx->ClearRenderTargetView(rtv.Get(), red);
    gctx1->ClearView(rtv.Get(), green, &right, 1);
    XR(xrReleaseSwapchainImage(sc, nullptr));
    XrCompositionLayerProjectionView pv[2] = {{XR_TYPE_COMPOSITION_LAYER_PROJECTION_VIEW},
                                              {XR_TYPE_COMPOSITION_LAYER_PROJECTION_VIEW}};
    for (int e = 0; e < 2; e++) {
      pv[e].pose = views[e].pose;
      pv[e].fov = views[e].fov;
      pv[e].subImage.swapchain = sc;
      pv[e].subImage.imageRect = {{e * 256, 0}, {256, 256}};
    }
    XrCompositionLayerProjection layer{XR_TYPE_COMPOSITION_LAYER_PROJECTION};
    layer.space = space;
    layer.viewCount = 2;
    layer.views = pv;
    const XrCompositionLayerBaseHeader* layers[] = {reinterpret_cast<XrCompositionLayerBaseHeader*>(&layer)};
    XrFrameEndInfo fei{XR_TYPE_FRAME_END_INFO};
    fei.displayTime = fs.predictedDisplayTime;
    fei.environmentBlendMode = XR_ENVIRONMENT_BLEND_MODE_OPAQUE;
    fei.layerCount = fs.shouldRender ? 1 : 0;
    fei.layers = layers;
    XR(xrEndFrame(session, &fei));
    return 0;
  };
  // Pictures are announced once the GPU has finished them: the last of a few frames, a moment later.
  const auto announced = [&] {
    CHECK(WaitForSingleObject(frame_ev, 1000) == WAIT_OBJECT_0);
    while (WaitForSingleObject(frame_ev, 100) == WAIT_OBJECT_0) {}
    return sh->latest.load();
  };
  for (int i = 0; i < 10; i++)
    if (frame(i == 9)) return 1;
  CHECK(sh->client_pid == GetCurrentProcessId());

  // --- The server takes the latest picture, as runtime_stream.cpp does.
  const uint64_t latest = announced();
  CHECK(latest != 0);
  if (!latest) return 1;
  const int s = nlr::LatestSlot(latest);
  const nlr::Slot& slot = sh->slots[s];
  ComPtr<ID3D11Texture2D> tex[2];
  ComPtr<IDXGIKeyedMutex> km[2];
  for (int e = 0; e < 2; e++) {
    CHECK(SUCCEEDED(sdev->OpenSharedResource(reinterpret_cast<HANDLE>(uintptr_t(slot.texture[e])), IID_PPV_ARGS(&tex[e]))));
    if (!tex[e] || FAILED(tex[e].As(&km[e]))) return 1;
    CHECK(km[e]->AcquireSync(nlr::kKeyReady, 1000) == S_OK);
  }
  CHECK(slot.frame == nlr::LatestFrame(latest));
  CHECK(slot.size == 256);
  for (int i = 0; i < 7; i++) CHECK(std::fabs(slot.pose[i] - head[i]) < 1e-5f);
  CHECK(slot.pose_time == t.time);   // the sample it was rendered with, not the last one it was given
  CHECK(std::fabs(slot.fov[0][0] - std::tan(-0.8f)) < 1e-4f && std::fabs(slot.fov[1][2] - std::tan(0.8f)) < 1e-4f);
  const uint32_t l = Read(sdev.Get(), sctx.Get(), tex[0].Get()).At(128, 128);
  const uint32_t r = Read(sdev.Get(), sctx.Get(), tex[1].Get()).At(128, 128);
  std::printf("left eye 0x%08X, right eye 0x%08X\n", l, r);
  CHECK(Near(l, 0xFF0000FF));   // RGBA8 little endian: red
  CHECK(Near(r, 0xFF00FF00));   // green

  // While the server holds that slot the runtime must keep streaming on the others, never waiting.
  const ULONGLONG t0 = GetTickCount64();
  for (int i = 0; i < 5; i++)
    if (frame()) return 1;
  const uint64_t after = announced();
  CHECK(nlr::LatestFrame(after) >= nlr::LatestFrame(latest) + 5);
  CHECK(nlr::LatestSlot(after) != s);
  CHECK(GetTickCount64() - t0 < 1000);
  for (int e = 1; e >= 0; e--) km[e]->ReleaseSync(nlr::kKeyFree);

  // A server killed while it holds a picture: the runtime makes new textures, and all of them can be taken again.
  {
    ComPtr<ID3D11Device> dead;
    CHECK(SUCCEEDED(D3D11CreateDevice(adapter.Get(), D3D_DRIVER_TYPE_UNKNOWN, nullptr, 0, nullptr, 0, D3D11_SDK_VERSION,
                                      &dead, nullptr, nullptr)));
    ComPtr<ID3D11Texture2D> held;
    ComPtr<IDXGIKeyedMutex> mutex;
    const HANDLE handle = reinterpret_cast<HANDLE>(uintptr_t(sh->slots[nlr::LatestSlot(after)].texture[0]));
    CHECK(SUCCEEDED(dead->OpenSharedResource(handle, IID_PPV_ARGS(&held))) && SUCCEEDED(held.As(&mutex)) &&
          mutex->AcquireSync(nlr::kKeyReady, 1000) == S_OK);
  }
  for (int i = 0; i < 6; i++)
    if (frame()) return 1;
  announced();
  for (const nlr::Slot& each : sh->slots)
    for (uint64_t handle : each.texture) {
      ComPtr<ID3D11Texture2D> texture;
      ComPtr<IDXGIKeyedMutex> mutex;
      CHECK(SUCCEEDED(sdev->OpenSharedResource(reinterpret_cast<HANDLE>(uintptr_t(handle)), IID_PPV_ARGS(&texture))) &&
            SUCCEEDED(texture.As(&mutex)) && mutex->AcquireSync(nlr::kKeyReady, 0) == S_OK);
      if (mutex) mutex->ReleaseSync(nlr::kKeyFree);
    }

  // A frame of one quad layer (a loading screen): a 0.5 m blue square 1 m ahead of the head, head-locked. The eye
  // pictures take the headset's size; the square covers the centre, the corners stay black.
  {
    XrReferenceSpaceCreateInfo vsci{XR_TYPE_REFERENCE_SPACE_CREATE_INFO};
    vsci.referenceSpaceType = XR_REFERENCE_SPACE_TYPE_VIEW;
    vsci.poseInReferenceSpace.orientation.w = 1;
    XrSpace viewSpace;
    XR(xrCreateReferenceSpace(session, &vsci, &viewSpace));
    XrSwapchainCreateInfo qci = swci;
    qci.width = qci.height = 64;
    qci.format = DXGI_FORMAT_R8G8B8A8_UNORM_SRGB;
    XrSwapchain quadSc;
    XR(xrCreateSwapchain(session, &qci, &quadSc));
    XrSwapchainImageD3D11KHR qimg{XR_TYPE_SWAPCHAIN_IMAGE_D3D11_KHR};
    uint32_t qn = 0;
    XR(xrEnumerateSwapchainImages(quadSc, 0, &qn, nullptr));
    std::vector<XrSwapchainImageD3D11KHR> qimgs(qn, qimg);
    XR(xrEnumerateSwapchainImages(quadSc, qn, &qn, reinterpret_cast<XrSwapchainImageBaseHeader*>(qimgs.data())));
    XrFrameState fs{XR_TYPE_FRAME_STATE};
    XR(xrWaitFrame(session, nullptr, &fs));
    XR(xrBeginFrame(session, nullptr));
    uint32_t idx;
    XR(xrAcquireSwapchainImage(quadSc, nullptr, &idx));
    XrSwapchainImageWaitInfo wi{XR_TYPE_SWAPCHAIN_IMAGE_WAIT_INFO};
    wi.timeout = XR_INFINITE_DURATION;
    XR(xrWaitSwapchainImage(quadSc, &wi));
    D3D11_RENDER_TARGET_VIEW_DESC rd{};
    rd.Format = DXGI_FORMAT_R8G8B8A8_UNORM_SRGB;
    rd.ViewDimension = D3D11_RTV_DIMENSION_TEXTURE2D;
    ComPtr<ID3D11RenderTargetView> rtv;
    CHECK(SUCCEEDED(gdev->CreateRenderTargetView(qimgs[idx].texture, &rd, &rtv)));
    const float blue[4] = {0, 0, 1, 1};
    if (rtv) gctx->ClearRenderTargetView(rtv.Get(), blue);
    XR(xrReleaseSwapchainImage(quadSc, nullptr));
    XrCompositionLayerQuad quad{XR_TYPE_COMPOSITION_LAYER_QUAD};
    quad.space = viewSpace;
    quad.eyeVisibility = XR_EYE_VISIBILITY_BOTH;
    quad.subImage.swapchain = quadSc;
    quad.subImage.imageRect = {{0, 0}, {64, 64}};
    quad.pose.orientation.w = 1;
    quad.pose.position.z = -1;
    quad.size = {0.5f, 0.5f};
    const XrCompositionLayerBaseHeader* qlayers[] = {reinterpret_cast<XrCompositionLayerBaseHeader*>(&quad)};
    XrFrameEndInfo fei{XR_TYPE_FRAME_END_INFO};
    fei.displayTime = fs.predictedDisplayTime;
    fei.environmentBlendMode = XR_ENVIRONMENT_BLEND_MODE_OPAQUE;
    fei.layerCount = 1;
    fei.layers = qlayers;
    XR(xrEndFrame(session, &fei));

    const uint64_t q = announced();
    const nlr::Slot& qs = sh->slots[nlr::LatestSlot(q)];
    ComPtr<ID3D11Texture2D> qt;
    ComPtr<IDXGIKeyedMutex> qk;
    CHECK(SUCCEEDED(sdev->OpenSharedResource(reinterpret_cast<HANDLE>(uintptr_t(qs.texture[0])), IID_PPV_ARGS(&qt))));
    if (qt && SUCCEEDED(qt.As(&qk)) && qk->AcquireSync(nlr::kKeyReady, 1000) == S_OK) {
      const Picture picture = Read(sdev.Get(), sctx.Get(), qt.Get());
      const uint32_t centre = picture.At(128, 128), corner = picture.At(5, 5);
      std::printf("quad layer: centre 0x%08X, corner 0x%08X\n", centre, corner);
      CHECK(Near(centre, 0xFFFF0000));   // blue
      CHECK(Near(corner, 0xFF000000));   // black
      qk->ReleaseSync(nlr::kKeyFree);
    } else {
      CHECK(!"quad frame acquired");
    }
  }

  // Hand joints: the right hand where the headset put it, the left one inactive; the server is asked for hands.
  {
    XrHandTrackerEXT trackers[2];
    for (int hand = 0; hand < 2; hand++) {
      XrHandTrackerCreateInfoEXT hci{XR_TYPE_HAND_TRACKER_CREATE_INFO_EXT};
      hci.hand = hand ? XR_HAND_RIGHT_EXT : XR_HAND_LEFT_EXT;
      hci.handJointSet = XR_HAND_JOINT_SET_DEFAULT_EXT;
      XR(xrCreateHandTrackerEXT(session, &hci, &trackers[hand]));
    }
    CHECK(sh->wanted_tracking.load() & nlp::kTrackHands);
    XrHandJointLocationEXT joints[XR_HAND_JOINT_COUNT_EXT];
    XrHandJointLocationsEXT loc{XR_TYPE_HAND_JOINT_LOCATIONS_EXT};
    loc.jointCount = XR_HAND_JOINT_COUNT_EXT;
    loc.jointLocations = joints;
    XrHandJointsLocateInfoEXT li2{XR_TYPE_HAND_JOINTS_LOCATE_INFO_EXT};
    li2.baseSpace = space;   // STAGE: the headset's own space
    li2.time = 1;
    XR(xrLocateHandJointsEXT(trackers[1], &li2, &loc));
    CHECK(loc.isActive && joints[5].locationFlags == 0xF && std::fabs(joints[5].pose.position.y - 1.05f) < 1e-5f &&
          std::fabs(joints[5].radius - 0.01f) < 1e-6f);
    XR(xrLocateHandJointsEXT(trackers[0], &li2, &loc));
    CHECK(!loc.isActive && joints[5].locationFlags == 0);
  }

  // Eye gaze: a pose action bound to the eye gaze profile, located in the view space, looks where the eyes look.
  {
    XrActionSetCreateInfo asci{XR_TYPE_ACTION_SET_CREATE_INFO};
    std::strcpy(asci.actionSetName, "test");
    std::strcpy(asci.localizedActionSetName, "Test");
    XrActionSet set;
    XR(xrCreateActionSet(inst, &asci, &set));
    XrActionCreateInfo aci{XR_TYPE_ACTION_CREATE_INFO};
    aci.actionType = XR_ACTION_TYPE_POSE_INPUT;
    std::strcpy(aci.actionName, "gaze");
    std::strcpy(aci.localizedActionName, "Gaze");
    XrAction gazeAction;
    XR(xrCreateAction(set, &aci, &gazeAction));
    XrPath profile, gazePath;
    XR(xrStringToPath(inst, "/interaction_profiles/ext/eye_gaze_interaction", &profile));
    XR(xrStringToPath(inst, "/user/eyes_ext/input/gaze_ext/pose", &gazePath));
    XrActionSuggestedBinding binding{gazeAction, gazePath};
    XrInteractionProfileSuggestedBinding sb{XR_TYPE_INTERACTION_PROFILE_SUGGESTED_BINDING};
    sb.interactionProfile = profile;
    sb.countSuggestedBindings = 1;
    sb.suggestedBindings = &binding;
    XR(xrSuggestInteractionProfileBindings(inst, &sb));
    CHECK(sh->wanted_tracking.load() & nlp::kTrackGaze);
    XrSessionActionSetsAttachInfo ai{XR_TYPE_SESSION_ACTION_SETS_ATTACH_INFO};
    ai.countActionSets = 1;
    ai.actionSets = &set;
    XR(xrAttachSessionActionSets(session, &ai));
    XrActiveActionSet active{set, XR_NULL_PATH};
    XrActionsSyncInfo si{XR_TYPE_ACTIONS_SYNC_INFO};
    si.countActiveActionSets = 1;
    si.activeActionSets = &active;
    XR(xrSyncActions(session, &si));
    XrActionStateGetInfo gi{XR_TYPE_ACTION_STATE_GET_INFO};
    gi.action = gazeAction;
    XrActionStatePose ps{XR_TYPE_ACTION_STATE_POSE};
    XR(xrGetActionStatePose(session, &gi, &ps));
    CHECK(ps.isActive);
    XrActionSpaceCreateInfo spci{XR_TYPE_ACTION_SPACE_CREATE_INFO};
    spci.action = gazeAction;
    spci.poseInActionSpace.orientation.w = 1;
    XrSpace gazeSpace, headSpace;
    XR(xrCreateActionSpace(session, &spci, &gazeSpace));
    XrReferenceSpaceCreateInfo hsci{XR_TYPE_REFERENCE_SPACE_CREATE_INFO};
    hsci.referenceSpaceType = XR_REFERENCE_SPACE_TYPE_VIEW;
    hsci.poseInReferenceSpace.orientation.w = 1;
    XR(xrCreateReferenceSpace(session, &hsci, &headSpace));
    XrSpaceLocation sl{XR_TYPE_SPACE_LOCATION};
    XR(xrLocateSpace(gazeSpace, headSpace, 1, &sl));
    // -Z rotated by the gaze orientation.
    const XrQuaternionf q = sl.pose.orientation;
    const float fx = -(2 * (q.x * q.z + q.w * q.y)), fy = -(2 * (q.y * q.z - q.w * q.x)),
                fz = -(1 - 2 * (q.x * q.x + q.y * q.y));
    std::printf("eye gaze in view space: (%.3f, %.3f, %.3f)\n", fx, fy, fz);
    CHECK((sl.locationFlags & XR_SPACE_LOCATION_ORIENTATION_VALID_BIT) && std::fabs(fx - 0.5f) < 1e-3f &&
          std::fabs(fy) < 1e-3f && std::fabs(fz + 0.866f) < 1e-3f);
  }

  // LOCAL starts at the head (here 45 degrees to the left, 1.6 m up, off the stage's centre), facing where it looks;
  // LOCAL_FLOOR and STAGE are the same on the floor.
  {
    XrReferenceSpaceCreateInfo lci{XR_TYPE_REFERENCE_SPACE_CREATE_INFO};
    lci.poseInReferenceSpace.orientation.w = 1;
    lci.referenceSpaceType = XR_REFERENCE_SPACE_TYPE_VIEW;
    XrSpace view, local, floor;
    XR(xrCreateReferenceSpace(session, &lci, &view));
    lci.referenceSpaceType = XR_REFERENCE_SPACE_TYPE_LOCAL;
    XR(xrCreateReferenceSpace(session, &lci, &local));
    lci.referenceSpaceType = XR_REFERENCE_SPACE_TYPE_LOCAL_FLOOR_EXT;
    XR(xrCreateReferenceSpace(session, &lci, &floor));
    XrSpaceVelocity hv{XR_TYPE_SPACE_VELOCITY};
    XrSpaceLocation hl{XR_TYPE_SPACE_LOCATION, &hv}, hf{XR_TYPE_SPACE_LOCATION}, hs{XR_TYPE_SPACE_LOCATION};
    XR(xrLocateSpace(view, local, 1, &hl));
    XR(xrLocateSpace(view, floor, 1, &hf));
    XR(xrLocateSpace(view, space, 1, &hs));   // STAGE: under the player too
    CHECK(std::fabs(hs.pose.position.x) < 1e-4f && std::fabs(hs.pose.position.y - 1.6f) < 1e-4f &&
          std::fabs(hs.pose.position.z) < 1e-4f);
    std::printf("head in LOCAL: (%.3f, %.3f, %.3f), rotation w %.4f; in LOCAL_FLOOR: y %.3f\n", hl.pose.position.x,
                hl.pose.position.y, hl.pose.position.z, hl.pose.orientation.w, hf.pose.position.y);
    CHECK(std::fabs(hl.pose.position.x) < 1e-4f && std::fabs(hl.pose.position.y) < 1e-4f &&
          std::fabs(hl.pose.position.z) < 1e-4f && std::fabs(std::fabs(hl.pose.orientation.w) - 1) < 1e-4f);
    CHECK((hv.velocityFlags & XR_SPACE_VELOCITY_LINEAR_VALID_BIT) && std::fabs(hv.linearVelocity.x) < 1e-4f &&
          std::fabs(hv.linearVelocity.z + 1) < 1e-4f);   // ahead in LOCAL too
    CHECK(std::fabs(hf.pose.position.x) < 1e-4f && std::fabs(hf.pose.position.y - 1.6f) < 1e-4f &&
          std::fabs(hf.pose.position.z) < 1e-4f);
  }

  xrDestroyInstance(inst);
  CHECK(sh->client_pid == 0);
  return 0;
}

int main(int argc, char** argv) {
  std::wstring dll;
  if (argc > 2 && std::strcmp(argv[1], "--serve") == 0)
    return TestEndToEnd(dll, std::max(1, std::atoi(argv[2])), argc > 3 ? argv[3] : nullptr);
  if (argc > 1) {
    dll.assign(argv[1], argv[1] + std::strlen(argv[1]));
  } else {
    wchar_t exe[MAX_PATH];
    GetModuleFileNameW(nullptr, exe, MAX_PATH);
    dll = exe;
    dll = dll.substr(0, dll.find_last_of(L"\\/") + 1) + L"openxr\\newlink-openxr.dll";
  }
  TestSeq();
  TestPickSlot();
  if (TestEndToEnd(dll, 0)) g_failures++;
  std::printf(g_failures ? "%d FAILED\n" : "all passed\n", g_failures);
  return g_failures ? 1 : 0;
}
