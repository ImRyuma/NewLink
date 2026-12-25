#include "environment_depth.h"

#include <android/log.h>

#define XR_USE_PLATFORM_ANDROID
#define XR_USE_GRAPHICS_API_OPENGL_ES
#include <EGL/egl.h>
#include <jni.h>
#include <openxr/openxr_platform.h>

#include <cstring>

#define LOGI(...) __android_log_print(ANDROID_LOG_INFO, "NewLink", __VA_ARGS__)

namespace {

template <typename F>
F Proc(XrInstance instance, const char* name) {
  PFN_xrVoidFunction f = nullptr;
  xrGetInstanceProcAddr(instance, name, &f);
  return reinterpret_cast<F>(f);
}

// A depth buffer value d of a frustum near..far is 1 / (1 / near - d * (1 / near - 1 / far)) metres away. far below
// near, or infinite, stands for no far plane.
constexpr float Z1(float near_z, float far_z) { return 1 / near_z - (far_z > near_z && far_z < 1e9f ? 1 / far_z : 0.0f); }
constexpr bool Near(float a, float b) { return a - b < 1e-3f && b - a < 1e-3f; }
static_assert(Near(1 / (1 / 0.1f - 1.0f * Z1(0.1f, 5.0f)), 5.0f), "depth 1 is the far plane");
static_assert(Near(1 / (1 / 0.1f - 0.9f * Z1(0.1f, 0.0f)), 1.0f), "no far plane: near / (1 - d)");

}  // namespace

void EnvironmentDepth::PickExtensions(const std::vector<XrExtensionProperties>& exts, std::vector<const char*>* enable) {
  for (auto& e : exts)
    if (!std::strcmp(e.extensionName, XR_META_ENVIRONMENT_DEPTH_EXTENSION_NAME)) offered_ = true;
  if (offered_) enable->push_back(XR_META_ENVIRONMENT_DEPTH_EXTENSION_NAME);
}

void EnvironmentDepth::Init(XrInstance instance, XrSystemId system, XrSession session) {
  instance_ = instance;
  session_ = session;
  if (!offered_) return;
  XrSystemEnvironmentDepthPropertiesMETA d{XR_TYPE_SYSTEM_ENVIRONMENT_DEPTH_PROPERTIES_META};
  XrSystemProperties sp{XR_TYPE_SYSTEM_PROPERTIES, &d};
  offered_ = XR_SUCCEEDED(xrGetSystemProperties(instance, system, &sp)) && d.supportsEnvironmentDepth;
  LOGI("environment depth: %s", offered_ ? "available" : "not on this headset");
}

bool EnvironmentDepth::Start() {
  auto create = Proc<PFN_xrCreateEnvironmentDepthProviderMETA>(instance_, "xrCreateEnvironmentDepthProviderMETA");
  auto create_swapchain = Proc<PFN_xrCreateEnvironmentDepthSwapchainMETA>(instance_, "xrCreateEnvironmentDepthSwapchainMETA");
  auto images = Proc<PFN_xrEnumerateEnvironmentDepthSwapchainImagesMETA>(instance_, "xrEnumerateEnvironmentDepthSwapchainImagesMETA");
  auto start = Proc<PFN_xrStartEnvironmentDepthProviderMETA>(instance_, "xrStartEnvironmentDepthProviderMETA");
  acquire_ = Proc<PFN_xrAcquireEnvironmentDepthImageMETA>(instance_, "xrAcquireEnvironmentDepthImageMETA");
  if (!create || !create_swapchain || !images || !start || !acquire_) return false;
  XrEnvironmentDepthProviderCreateInfoMETA pi{XR_TYPE_ENVIRONMENT_DEPTH_PROVIDER_CREATE_INFO_META};
  XrResult r = create(session_, &pi, &provider_);
  XrEnvironmentDepthSwapchainCreateInfoMETA si{XR_TYPE_ENVIRONMENT_DEPTH_SWAPCHAIN_CREATE_INFO_META};
  if (XR_SUCCEEDED(r)) r = create_swapchain(provider_, &si, &swapchain_);
  uint32_t n = 0;
  if (XR_SUCCEEDED(r)) r = images(swapchain_, 0, &n, nullptr);
  std::vector<XrSwapchainImageOpenGLESKHR> im(n, {XR_TYPE_SWAPCHAIN_IMAGE_OPENGL_ES_KHR});
  if (XR_SUCCEEDED(r)) r = images(swapchain_, n, &n, reinterpret_cast<XrSwapchainImageBaseHeader*>(im.data()));
  if (XR_SUCCEEDED(r)) r = start(provider_);
  LOGI("environment depth: started (%d), %u images", int(r), n);
  if (XR_FAILED(r)) return false;
  textures_.clear();
  for (auto& i : im) {
    textures_.push_back(i.image);
    glBindTexture(GL_TEXTURE_2D_ARRAY, i.image);
    glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_MIN_FILTER, GL_NEAREST);   // depth textures have no linear filter
    glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
  }
  glBindTexture(GL_TEXTURE_2D_ARRAY, 0);
  return true;
}

void EnvironmentDepth::Stop() {
  if (!provider_) return;
  Proc<PFN_xrStopEnvironmentDepthProviderMETA>(instance_, "xrStopEnvironmentDepthProviderMETA")(provider_);
  if (swapchain_) Proc<PFN_xrDestroyEnvironmentDepthSwapchainMETA>(instance_, "xrDestroyEnvironmentDepthSwapchainMETA")(swapchain_);
  Proc<PFN_xrDestroyEnvironmentDepthProviderMETA>(instance_, "xrDestroyEnvironmentDepthProviderMETA")(provider_);
  provider_ = XR_NULL_HANDLE;
  swapchain_ = XR_NULL_HANDLE;
  LOGI("environment depth: stopped");
}

const EnvironmentDepth::Frame* EnvironmentDepth::Update(bool on, XrSpace space, XrTime time) {
  if (!on || !offered_) {
    Stop();
    refused_ = false;
    return nullptr;
  }
  if (refused_) return nullptr;
  if (!provider_ && !Start()) {
    Stop();
    refused_ = true;   // until it is switched on again
    return nullptr;
  }
  XrEnvironmentDepthImageAcquireInfoMETA ai{XR_TYPE_ENVIRONMENT_DEPTH_IMAGE_ACQUIRE_INFO_META, nullptr, space, time};
  XrEnvironmentDepthImageMETA im{XR_TYPE_ENVIRONMENT_DEPTH_IMAGE_META};
  for (auto& v : im.views) v.type = XR_TYPE_ENVIRONMENT_DEPTH_IMAGE_VIEW_META;
  // "Not available yet" is a success code.
  if (acquire_(provider_, &ai, &im) != XR_SUCCESS || im.swapchainIndex >= textures_.size() || !(im.nearZ > 0)) return nullptr;
  frame_.texture = textures_[im.swapchainIndex];
  for (int e = 0; e < 2; e++) {
    frame_.pose[e] = im.views[e].pose;
    frame_.fov[e] = im.views[e].fov;
  }
  frame_.z0 = 1 / im.nearZ;
  frame_.z1 = Z1(im.nearZ, im.farZ);
  return &frame_;
}
