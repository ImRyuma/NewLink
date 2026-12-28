// Space warp (experimental): the PC renders and sends every other picture and the headset makes the missing ones. Motion is
// measured between the last two pictures by the Snapdragon's GPU (GL_QCOM_motion_estimation). Then either
// - the runtime makes them (XR_FB_space_warp, Quest): it takes the motion and a depth, which a video does not have and is
//   a constant here;
// - or NewLink does (`own`, the other headsets): the last picture is drawn again on a grid whose points went on moving.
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
  void SetOwn(bool own) { own_ = own; }   // before the first Update
  bool own() const { return own_; }
  // Not refused so far. The first Update makes the textures and swapchains; anything that fails ends it for the session.
  bool usable() const { return estimate_ && (own_ || (width_ > 0 && height_ > 0)) && !failed_; }
  void Fail(const char* why);
  // A new picture of an eye, drawn in `picture` (sRGB texture, bottom row first). pose_ns: the time its pose was predicted
  // for; frame_ns: the time between two pictures the PC is asked for.
  void Update(XrSession session, int eye, GLuint picture, const nlw::PictureView& view, int64_t pose_ns, int64_t frame_ns);
  // own: measures what Update left to do for an eye, if anything. The left eye's comes with its new picture, the right
  // eye's with the next frame, so that neither frame carries both.
  void Measure(int eye);
  // own: a texture of how far each point moves in one frame of the PC, in NDC, the head's turn left out (the runtime does
  // that part). 0 while there is no motion yet.
  GLuint Moves(int eye) const;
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
    GLuint small[2] = {};   // the same, kCoarse times smaller
    int now = 0;            // the newest in luma
    int pictures = 0;       // consecutive ones, up to 2
    nlw::PictureView view;
    nlw::Mat3 before{};     // nlw::PreviousFromCurrent of the last two pictures
    float scale = 1;        // nlw::MotionScale of them
    bool pending = false;   // not measured yet
    GLuint chosen = 0;      // the game's own motion, a vector per block, as last measured
    float chosen_scale = 1; // nlw::MotionScale of the pictures it was measured on
    bool known = false;     // measured since the pictures follow each other
    GLuint moves = 0;       // own
    int64_t pose_ns = 0;
    XrCompositionLayerSpaceWarpInfoFB info{XR_TYPE_COMPOSITION_LAYER_SPACE_WARP_INFO_FB};
  };
  bool Init(XrSession session);
  bool MakeTarget(XrSession session, Target& t, int64_t format, XrSwapchainUsageFlags usage);
  void DrawTo(GLuint texture, int w, int h);
  void Restore();
  using EstimateMotion = void (*)(GLuint ref, GLuint target, GLuint output);
  EstimateMotion estimate_ = nullptr;
  int width_ = 0, height_ = 0;
  int luma_w_ = 0, luma_h_ = 0, block_x_ = 0, block_y_ = 0;
  bool own_ = false, ready_ = false, failed_ = false, checked_ = false;
  GLuint fbo_ = 0, vao_ = 0, sampler_ = 0;
  GLuint aligned_[2] = {}, vectors_[2] = {};   // of the pictures compared: full size, small
  GLuint chosen_ = 0;     // of the small ones
  GLuint trust_ = 0;
  GLuint flow_[2] = {};   // what is taken out before comparing them (none for the small ones)
  GLuint turn_[3] = {};   // the game's turn of the whole picture: none, from the small pictures, refined
  GLuint luma_program_ = 0, align_program_ = 0, trust_program_ = 0, fit_program_ = 0, choose_program_ = 0, fill_program_ = 0;
  GLuint motion_program_ = 0;
  Eye eye_[2];
  int turn_eye_ = 0;      // the runtime's warp: the eye measured with this picture
};
