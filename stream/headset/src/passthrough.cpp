#include "passthrough.h"

#include <android/log.h>

#include <cstring>

#define LOGI(...) __android_log_print(ANDROID_LOG_INFO, "NewLink", __VA_ARGS__)
#define LOGE(...) __android_log_print(ANDROID_LOG_ERROR, "NewLink", __VA_ARGS__)

namespace {

template <typename F>
F Proc(XrInstance instance, const char* name) {
  PFN_xrVoidFunction f = nullptr;
  xrGetInstanceProcAddr(instance, name, &f);
  return reinterpret_cast<F>(f);
}

}  // namespace

void Passthrough::PickExtensions(const std::vector<XrExtensionProperties>& exts, std::vector<const char*>* enable) {
  auto pick = [&](const char* name) {
    for (auto& e : exts)
      if (!std::strcmp(e.extensionName, name)) {
        enable->push_back(name);
        return true;
      }
    return false;
  };
  fb_ = pick(XR_FB_PASSTHROUGH_EXTENSION_NAME);
  htc_ = !fb_ && pick(XR_HTC_PASSTHROUGH_EXTENSION_NAME);
  boundary_ = fb_ && pick(XR_META_BOUNDARY_VISIBILITY_EXTENSION_NAME);
}

void Passthrough::Init(XrInstance instance, XrSystemId system, XrSession session) {
  instance_ = instance;
  session_ = session;
  uint32_t n = 0;
  xrEnumerateEnvironmentBlendModes(instance, system, XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO, 0, &n, nullptr);
  std::vector<XrEnvironmentBlendMode> modes(n);
  if (n && XR_SUCCEEDED(xrEnumerateEnvironmentBlendModes(instance, system, XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO, n,
                                                         &n, modes.data())))
    for (auto m : modes) alpha_blend_ = alpha_blend_ || m == XR_ENVIRONMENT_BLEND_MODE_ALPHA_BLEND;
  if (boundary_) {
    XrSystemBoundaryVisibilityPropertiesMETA b{XR_TYPE_SYSTEM_BOUNDARY_VISIBILITY_PROPERTIES_META};
    XrSystemProperties sp{XR_TYPE_SYSTEM_PROPERTIES, &b};
    boundary_ = XR_SUCCEEDED(xrGetSystemProperties(instance, system, &sp)) && b.supportsBoundaryVisibility;
  }
  LOGI("passthrough: %s, alpha blend mode %s, boundary %s", fb_ ? "XR_FB_passthrough" : htc_ ? "XR_HTC_passthrough" : "no extension",
       alpha_blend_ ? "yes" : "no", boundary_ ? "can be hidden" : "stays");
}

XrResult Passthrough::MakeFeature() {
  if (fb_feature_) return XR_SUCCESS;
  auto create = Proc<PFN_xrCreatePassthroughFB>(instance_, "xrCreatePassthroughFB");
  XrPassthroughCreateInfoFB ci{XR_TYPE_PASSTHROUGH_CREATE_INFO_FB, nullptr, XR_PASSTHROUGH_IS_RUNNING_AT_CREATION_BIT_FB};
  return create ? create(session_, &ci, &fb_feature_) : XR_ERROR_FUNCTION_UNSUPPORTED;
}

// The layer runs from its creation and is given to every frame until it is destroyed.
XrResult Passthrough::MakeLayer(XrPassthroughLayerPurposeFB purpose, XrPassthroughLayerFB* layer,
                                XrCompositionLayerPassthroughFB* composition) {
  auto create = Proc<PFN_xrCreatePassthroughLayerFB>(instance_, "xrCreatePassthroughLayerFB");
  XrPassthroughLayerCreateInfoFB li{XR_TYPE_PASSTHROUGH_LAYER_CREATE_INFO_FB, nullptr, fb_feature_,
                                    XR_PASSTHROUGH_IS_RUNNING_AT_CREATION_BIT_FB, purpose};
  const XrResult r = create ? create(session_, &li, layer) : XR_ERROR_FUNCTION_UNSUPPORTED;
  composition->flags = XR_COMPOSITION_LAYER_BLEND_TEXTURE_SOURCE_ALPHA_BIT;
  composition->layerHandle = *layer;
  return r;
}

bool Passthrough::Show(bool on) {
  if (!on) {
    refused_ = false;
    if (shown_) {
      DestroyRoom();
      shown_ = false;
      LOGI("passthrough: off");
    }
    return false;
  }
  if (shown_ || refused_ || !available()) return shown_;
  XrResult r = XR_ERROR_FEATURE_UNSUPPORTED;
  if (fb_) {
    r = MakeFeature();
    if (XR_SUCCEEDED(r)) r = MakeLayer(XR_PASSTHROUGH_LAYER_PURPOSE_RECONSTRUCTION_FB, &fb_layer_, &fb_composition_);
  } else if (htc_) {
    auto create = Proc<PFN_xrCreatePassthroughHTC>(instance_, "xrCreatePassthroughHTC");
    XrPassthroughCreateInfoHTC ci{XR_TYPE_PASSTHROUGH_CREATE_INFO_HTC, nullptr, XR_PASSTHROUGH_FORM_PLANAR_HTC};
    if (create) r = create(session_, &ci, &htc_feature_);
    htc_composition_.passthrough = htc_feature_;
    htc_composition_.color = {XR_TYPE_PASSTHROUGH_COLOR_HTC, nullptr, 1.0f};
  }
  if (XR_FAILED(r)) {
    DestroyRoom();
    refused_ = !alpha_blend_;
  }
  shown_ = !refused_;
  LOGI("passthrough: %s (%d)", XR_SUCCEEDED(r) ? "on" : shown_ ? "on, alpha blend mode" : "refused by the runtime", int(r));
  return shown_;
}

void Passthrough::DestroyRoom() {
  if (fb_layer_) Proc<PFN_xrDestroyPassthroughLayerFB>(instance_, "xrDestroyPassthroughLayerFB")(fb_layer_);
  if (htc_feature_) Proc<PFN_xrDestroyPassthroughHTC>(instance_, "xrDestroyPassthroughHTC")(htc_feature_);
  fb_layer_ = XR_NULL_HANDLE;
  htc_feature_ = XR_NULL_HANDLE;
  DestroyFeature();
}

void Passthrough::DestroyWindow() {
  if (window_) Proc<PFN_xrDestroyGeometryInstanceFB>(instance_, "xrDestroyGeometryInstanceFB")(window_);
  if (window_mesh_) Proc<PFN_xrDestroyTriangleMeshFB>(instance_, "xrDestroyTriangleMeshFB")(window_mesh_);
  if (window_layer_) Proc<PFN_xrDestroyPassthroughLayerFB>(instance_, "xrDestroyPassthroughLayerFB")(window_layer_);
  window_ = XR_NULL_HANDLE;
  window_mesh_ = XR_NULL_HANDLE;
  window_layer_ = XR_NULL_HANDLE;
  DestroyFeature();
}

void Passthrough::DestroyFeature() {
  if (!fb_feature_ || fb_layer_ || window_layer_) return;
  Proc<PFN_xrDestroyPassthroughFB>(instance_, "xrDestroyPassthroughFB")(fb_feature_);
  fb_feature_ = XR_NULL_HANDLE;
}

void Passthrough::SetWindow(const XrPosef* pose, XrExtent2Df size, XrSpace space, XrTime time) {
  if (!pose) {
    window_refused_ = false;
    if (window_) DestroyWindow();
    return;
  }
  if (!fb_ || window_refused_) return;
  const XrVector3f scale{size.width, size.height, 1};
  if (!window_) {
    auto mesh = Proc<PFN_xrCreateTriangleMeshFB>(instance_, "xrCreateTriangleMeshFB");
    auto instance = Proc<PFN_xrCreateGeometryInstanceFB>(instance_, "xrCreateGeometryInstanceFB");
    XrResult r = mesh && instance ? MakeFeature() : XR_ERROR_FUNCTION_UNSUPPORTED;
    if (XR_SUCCEEDED(r)) r = MakeLayer(XR_PASSTHROUGH_LAYER_PURPOSE_PROJECTED_FB, &window_layer_, &window_composition_);
    const XrVector3f corners[4] = {{-0.5f, -0.5f, 0}, {0.5f, -0.5f, 0}, {0.5f, 0.5f, 0}, {-0.5f, 0.5f, 0}};
    const uint32_t triangles[6] = {0, 1, 2, 0, 2, 3};
    XrTriangleMeshCreateInfoFB mi{XR_TYPE_TRIANGLE_MESH_CREATE_INFO_FB};
    mi.windingOrder = XR_WINDING_ORDER_UNKNOWN_FB;
    mi.vertexCount = 4;
    mi.vertexBuffer = corners;
    mi.triangleCount = 2;
    mi.indexBuffer = triangles;
    if (XR_SUCCEEDED(r)) r = mesh(session_, &mi, &window_mesh_);
    XrGeometryInstanceCreateInfoFB gi{XR_TYPE_GEOMETRY_INSTANCE_CREATE_INFO_FB, nullptr, window_layer_, window_mesh_, space, *pose, scale};
    if (XR_SUCCEEDED(r)) r = instance(session_, &gi, &window_);
    LOGI("passthrough: window %s (%d)", XR_SUCCEEDED(r) ? "open" : "refused by the runtime", int(r));
    if (XR_FAILED(r)) {
      DestroyWindow();
      window_refused_ = true;
      return;
    }
  }
  XrGeometryInstanceTransformFB t{XR_TYPE_GEOMETRY_INSTANCE_TRANSFORM_FB, nullptr, space, time, *pose, scale};
  if (auto move = Proc<PFN_xrGeometryInstanceSetTransformFB>(instance_, "xrGeometryInstanceSetTransformFB")) move(window_, &t);
}

const XrCompositionLayerBaseHeader* Passthrough::Layer() const {
  if (fb_layer_) return reinterpret_cast<const XrCompositionLayerBaseHeader*>(&fb_composition_);
  if (htc_feature_) return reinterpret_cast<const XrCompositionLayerBaseHeader*>(&htc_composition_);
  return nullptr;
}

void Passthrough::HideBoundary(bool hide, int64_t now_ns) {
  if (!boundary_) return;
  if (hide != boundary_wanted_hidden_) {
    boundary_wanted_hidden_ = hide;
    boundary_retry_ns_ = 0;
  }
  // The runtime refuses until it has shown the passthrough, and may bring the boundary back itself: asked again.
  if (hide == boundary_hidden_ || now_ns < boundary_retry_ns_) return;
  boundary_retry_ns_ = now_ns + 1000000000;
  auto request = Proc<PFN_xrRequestBoundaryVisibilityMETA>(instance_, "xrRequestBoundaryVisibilityMETA");
  const XrResult r = request ? request(session_, hide ? XR_BOUNDARY_VISIBILITY_SUPPRESSED_META
                                                      : XR_BOUNDARY_VISIBILITY_NOT_SUPPRESSED_META)
                             : XR_ERROR_FUNCTION_UNSUPPORTED;
  if (r == XR_SUCCESS) boundary_hidden_ = hide;   // "not allowed" is a success code too
  LOGI("boundary: %s (%d)", hide ? "hidden" : "back", int(r));
}

void Passthrough::OnEvent(const XrEventDataBuffer& ev) {
  if (ev.type == XR_TYPE_EVENT_DATA_BOUNDARY_VISIBILITY_CHANGED_META) {
    boundary_hidden_ = reinterpret_cast<const XrEventDataBoundaryVisibilityChangedMETA&>(ev).boundaryVisibility ==
                       XR_BOUNDARY_VISIBILITY_SUPPRESSED_META;
  } else if (ev.type == XR_TYPE_EVENT_DATA_PASSTHROUGH_STATE_CHANGED_FB && fb_feature_) {
    const auto flags = reinterpret_cast<const XrEventDataPassthroughStateChangedFB&>(ev).flags;
    LOGE("passthrough: state changed 0x%llx", static_cast<unsigned long long>(flags));
    if (flags & (XR_PASSTHROUGH_STATE_CHANGED_REINIT_REQUIRED_BIT_FB | XR_PASSTHROUGH_STATE_CHANGED_NON_RECOVERABLE_ERROR_BIT_FB)) {
      DestroyWindow();   // made again at the next frame, unless they cannot be
      DestroyRoom();
      shown_ = false;
      refused_ = window_refused_ = (flags & XR_PASSTHROUGH_STATE_CHANGED_NON_RECOVERABLE_ERROR_BIT_FB) != 0;
    }
  }
}
