// How far the real room is, seen from each eye: XR_META_environment_depth (Quest 3 and 3S). Used in the passthrough
// home so that real hands and objects hide the virtual things behind them (scene.cpp). Needs Meta's spatial data
// permission; runs only while it is used.
#pragma once
#include <GLES3/gl3.h>
#include <openxr/openxr.h>

#include <cstdint>
#include <vector>

class EnvironmentDepth {
 public:
  struct Frame {
    GLuint texture;            // GL_TEXTURE_2D_ARRAY, a layer per eye; valid until xrEndFrame
    XrPosef pose[2];           // where each layer was seen from
    XrFovf fov[2];
    float z0, z1;              // 1 / metres = z0 - depth * z1
  };

  void PickExtensions(const std::vector<XrExtensionProperties>& exts, std::vector<const char*>* enable);
  void Init(XrInstance instance, XrSystemId system, XrSession session);
  bool available() const { return offered_; }
  // Once per frame, between xrBeginFrame and xrEndFrame: starts or stops it as `on` says. The room's depth for this
  // frame with poses in `space`, or null: off, not ready yet, or refused.
  const Frame* Update(bool on, XrSpace space, XrTime time);

 private:
  bool Start();
  void Stop();

  XrInstance instance_ = XR_NULL_HANDLE;
  XrSession session_ = XR_NULL_HANDLE;
  bool offered_ = false, refused_ = false;
  XrEnvironmentDepthProviderMETA provider_ = XR_NULL_HANDLE;
  XrEnvironmentDepthSwapchainMETA swapchain_ = XR_NULL_HANDLE;
  PFN_xrAcquireEnvironmentDepthImageMETA acquire_ = nullptr;
  std::vector<GLuint> textures_;
  Frame frame_{};
};
