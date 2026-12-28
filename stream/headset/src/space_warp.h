// Space warp (experimental): the PC renders and sends every other picture and the headset's runtime makes the missing
// ones (XR_FB_space_warp, Meta). The runtime wants motion vectors and depth, which a video does not have: the vectors are
// measured between the last two pictures by the Snapdragon's GPU (GL_QCOM_motion_estimation), the depth is a constant.
#pragma once
#include "xr_vendor.h"

#include <GLES3/gl3.h>

#include <vector>

#include "space_warp_math.h"

class SpaceWarp {
 public:
  // With the GL context current: whether its GPU driver can measure motion.
  bool FindMotionEstimation();
  // The size the runtime recommends for the motion vectors (XrSystemSpaceWarpPropertiesFB), once the session exists.
  void SetSize(uint32_t width, uint32_t height) { width_ = int(width); height_ = int(height); }
  // Not refused so far. The first Update makes the textures and swapchains; anything that fails ends it for the session.
  bool usable() const { return estimate_ && width_ > 0 && height_ > 0 && !failed_; }
  void Fail(const char* why);
  // A new picture of an eye, drawn in `picture` (sRGB texture, bottom row first). pose_ns: the time its pose was predicted
  // for; frame_ns: the time between two pictures the PC is asked for.
  void Update(XrSession session, int eye, GLuint picture, const nlw::PictureView& view, int64_t pose_ns, int64_t frame_ns);
  // To chain to each projection view, or null while there is no motion yet. `repeated`: the picture was already shown,
  // nothing moved since: the runtime only turns it.
  const XrCompositionLayerSpaceWarpInfoFB* Info(int eye, bool repeated);
  void Forget() { eye_[0].pictures = eye_[1].pictures = 0; }   // the next picture does not follow the last one
  void Shutdown();

 private:
  struct Target {
    XrSwapchain handle = XR_NULL_HANDLE;
    std::vector<XrSwapchainImageOpenGLESKHR> images;
  };
  struct Eye {
    Target motion, depth;
    GLuint luma[2] = {};    // brightness of the last two pictures
    int now = 0;            // the newest in luma
    int pictures = 0;       // consecutive ones, up to 2
    nlw::PictureView view;
    int64_t pose_ns = 0;
    XrCompositionLayerSpaceWarpInfoFB info{XR_TYPE_COMPOSITION_LAYER_SPACE_WARP_INFO_FB};
  };
  bool Init(XrSession session);
  bool MakeTarget(XrSession session, Target& t, int64_t format, XrSwapchainUsageFlags usage);
  void DrawTo(GLuint texture, int w, int h);
  using EstimateMotion = void (*)(GLuint ref, GLuint target, GLuint output);
  EstimateMotion estimate_ = nullptr;
  int width_ = 0, height_ = 0;
  int luma_w_ = 0, luma_h_ = 0, block_x_ = 0, block_y_ = 0;
  bool ready_ = false, failed_ = false, checked_ = false;
  GLuint fbo_ = 0, vao_ = 0, sampler_ = 0, aligned_ = 0, vectors_ = 0;
  GLuint luma_program_ = 0, align_program_ = 0, motion_program_ = 0;
  Eye eye_[2];
};
