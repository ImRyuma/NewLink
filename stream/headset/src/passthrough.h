// The real room, seen through the headset's cameras behind what NewLink draws: XR_FB_passthrough (Meta, PICO),
// XR_HTC_passthrough (VIVE) or the ALPHA_BLEND blend mode. The app never gets the camera pictures: the runtime shows
// them wherever the layers above are transparent. Made only while the room is shown.
#pragma once
#include <openxr/openxr.h>

#include <cstdint>
#include <vector>

class Passthrough {
 public:
  // The runtime's extension list, then its instance and session.
  void PickExtensions(const std::vector<XrExtensionProperties>& exts, std::vector<const char*>* enable);
  void Init(XrInstance instance, XrSystemId system, XrSession session);
  bool available() const { return fb_ || htc_ || alpha_blend_; }
  // Once per frame: whether the room is wanted. False when it is not, or when the runtime refuses it (tried again the
  // next time it is switched on).
  bool Show(bool on);
  // Meta: no boundary while the user sees the real room anyway, back at once otherwise.
  void HideBoundary(bool hide, int64_t now_ns);
  // While shown: the layer that goes before all others (null: none needed), and the frame's blend mode.
  const XrCompositionLayerBaseHeader* Layer() const;
  XrEnvironmentBlendMode BlendMode() const {
    return shown_ && !fb_layer_ && !htc_feature_ ? XR_ENVIRONMENT_BLEND_MODE_ALPHA_BLEND : XR_ENVIRONMENT_BLEND_MODE_OPAQUE;
  }
  void OnEvent(const XrEventDataBuffer& ev);
  // Meta: a flat window on the real room, over everything if its layer goes last (needs XR_FB_triangle_mesh, enabled by
  // KeyboardView). Once per frame: where it is and its size in metres; null closes it. Null layer: no window.
  void SetWindow(const XrPosef* pose, XrExtent2Df size, XrSpace space, XrTime time);
  const XrCompositionLayerBaseHeader* WindowLayer() const {
    return window_ ? reinterpret_cast<const XrCompositionLayerBaseHeader*>(&window_composition_) : nullptr;
  }

 private:
  XrResult MakeFeature();   // XR_FB_passthrough's, one for the room and the window
  XrResult MakeLayer(XrPassthroughLayerPurposeFB purpose, XrPassthroughLayerFB* layer, XrCompositionLayerPassthroughFB* composition);
  void DestroyRoom();
  void DestroyWindow();
  void DestroyFeature();    // once neither uses it

  XrInstance instance_ = XR_NULL_HANDLE;
  XrSession session_ = XR_NULL_HANDLE;
  bool fb_ = false, htc_ = false, alpha_blend_ = false, boundary_ = false;   // offered by the runtime
  bool shown_ = false, refused_ = false;
  XrPassthroughFB fb_feature_ = XR_NULL_HANDLE;
  XrPassthroughLayerFB fb_layer_ = XR_NULL_HANDLE;
  XrPassthroughHTC htc_feature_ = XR_NULL_HANDLE;
  XrCompositionLayerPassthroughFB fb_composition_{XR_TYPE_COMPOSITION_LAYER_PASSTHROUGH_FB};
  XrCompositionLayerPassthroughHTC htc_composition_{XR_TYPE_COMPOSITION_LAYER_PASSTHROUGH_HTC};
  bool window_refused_ = false;
  XrPassthroughLayerFB window_layer_ = XR_NULL_HANDLE;
  XrTriangleMeshFB window_mesh_ = XR_NULL_HANDLE;
  XrGeometryInstanceFB window_ = XR_NULL_HANDLE;
  XrCompositionLayerPassthroughFB window_composition_{XR_TYPE_COMPOSITION_LAYER_PASSTHROUGH_FB};
  bool boundary_wanted_hidden_ = false, boundary_hidden_ = false;
  int64_t boundary_retry_ns_ = 0;
};
