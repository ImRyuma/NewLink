#include "space_warp.h"

#include <EGL/egl.h>
#include <android/log.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <string>

#define LOGI(...) __android_log_print(ANDROID_LOG_INFO, "NewLink", __VA_ARGS__)
#define LOGE(...) __android_log_print(ANDROID_LOG_ERROR, "NewLink", __VA_ARGS__)

namespace {

// GL_QCOM_motion_estimation, missing from the NDK's headers.
constexpr GLenum kSearchBlockX = 0x8C90, kSearchBlockY = 0x8C91;
// The pictures are compared at about this size: an 8-pixel block is then under a degree, and the search stays cheap.
constexpr int kLumaSize = 1024;
// No depth is streamed: everything is said to be this far (metres). Far enough that the runtime's own correction for a
// moving head does nothing visible, as without space warp, but not at the far plane, which means "nothing drawn here" and
// would make the runtime ignore our vectors.
constexpr float kDistance = 20.0f, kNear = 0.1f;
// Older than this, the previous picture says nothing about the motion now (a pause, a loading screen).
constexpr int64_t kMaxGapNs = 250'000'000;

const char* kVs = R"(#version 300 es
out highp vec2 uv;
void main() {
  uv = vec2(float((gl_VertexID << 1) & 2), float(gl_VertexID & 2));
  gl_Position = vec4(uv * 2.0 - 1.0, 0.0, 1.0);
})";

// Brightness, back on a perceptual scale (the sRGB texture reads as linear light): four samples per pixel.
const char* kLumaFs = R"(#version 300 es
precision highp float;
uniform sampler2D tex;
uniform vec2 px;
in vec2 uv;
out float luma;
void main() {
  vec2 o = px * 0.25;
  vec3 c = texture(tex, uv + o).rgb + texture(tex, uv - o).rgb + texture(tex, uv + vec2(o.x, -o.y)).rgb +
           texture(tex, uv + vec2(-o.x, o.y)).rgb;
  luma = sqrt(dot(c * 0.25, vec3(0.2126, 0.7152, 0.0722)));
})";

// The previous picture turned to the current head pose, so that only what moved in the game is left to find.
const char* kAlignFs = R"(#version 300 es
precision highp float;
uniform sampler2D tex;
uniform mat3 before;   // nlw::PreviousFromCurrent
in vec2 uv;
out float luma;
void main() {
  vec3 p = before * vec3(uv * 2.0 - 1.0, 1.0);
  luma = p.z > 0.0 ? texture(tex, p.xy / p.z * 0.5 + 0.5).r : 0.0;
})";

// Measured vectors to what XR_FB_space_warp wants: current minus previous position of the same point, in NDC, the head's
// turn included. The vectors go from the current picture to the turned previous one, in pixels.
const char* kMotionFs = R"(#version 300 es
precision highp float;
uniform highp sampler2D vectors;
uniform sampler2D now;
uniform sampler2D aligned;
uniform mat3 before;
uniform vec2 px;       // size of a pixel of the compared pictures in uv
uniform vec2 block;    // size of a search block in uv
uniform float scale;   // nlw::MotionScale
uniform bool own;      // for NewLink's own grid: only what moved in the game, and which way it goes on
in vec2 uv;
out vec4 motion;

void Order(inout vec2 a, inout vec2 b) { vec2 t = min(a, b); b = max(a, b); a = t; }

// Median of the 3 x 3 blocks around: a block that matched the wrong place does not tear a hole in the picture.
vec2 Vector() {
  vec2 v[9];
  for (int i = 0; i < 9; i++) v[i] = texture(vectors, uv + vec2(float(i % 3 - 1), float(i / 3 - 1)) * block).xy;
  Order(v[1], v[2]); Order(v[4], v[5]); Order(v[7], v[8]);
  Order(v[0], v[1]); Order(v[3], v[4]); Order(v[6], v[7]);
  Order(v[1], v[2]); Order(v[4], v[5]); Order(v[7], v[8]);
  Order(v[0], v[3]); Order(v[5], v[8]); Order(v[4], v[7]);
  Order(v[3], v[6]); Order(v[1], v[4]); Order(v[2], v[5]);
  Order(v[4], v[7]); Order(v[4], v[2]); Order(v[6], v[4]);
  Order(v[4], v[2]);
  return v[4] * px;
}

void main() {
  vec2 at = uv * 2.0 - 1.0, v = Vector();
  vec3 p = before * vec3(at, 1.0);
  // Kept only where it explains the picture at least as well as no motion (a cut, a snap turn), and where the previous
  // picture had something to compare.
  float moved = 0.0, still = 0.0;
  for (int i = 0; i < 16; i++) {   // over the block and a little around
    vec2 o = (vec2(float(i & 3), float(i >> 2)) * 3.0 - 4.5) * px;
    float c = texture(now, uv + o).r;
    moved += abs(c - texture(aligned, uv + v + o).r);
    still += abs(c - texture(aligned, uv + o).r);
  }
  // Drawing a still menu slightly off at every other frame would show: there, motion has to explain the picture better.
  if (moved > still + (own ? -0.08 : 0.08) || p.z <= 0.0 || any(greaterThan(abs(p.xy), vec2(p.z)))) v = vec2(0.0);
  if (own) {
    motion = vec4(-v * scale * 2.0, 0.0, 0.0);
    return;
  }
  p = before * vec3(at + v * scale * 2.0, 1.0);
  motion = vec4(p.z > 0.0 ? at - p.xy / p.z : vec2(0.0), 0.0, 0.0);
})";

GLuint Program(const char* fs) {
  const GLuint p = glCreateProgram();
  const char* src[] = {kVs, fs};
  for (int i = 0; i < 2; i++) {
    const GLuint s = glCreateShader(i ? GL_FRAGMENT_SHADER : GL_VERTEX_SHADER);
    glShaderSource(s, 1, &src[i], nullptr);
    glCompileShader(s);
    glAttachShader(p, s);
    glDeleteShader(s);
  }
  glLinkProgram(p);
  GLint ok = 0;
  glGetProgramiv(p, GL_LINK_STATUS, &ok);
  if (ok) return p;
  char log[1024] = "";
  glGetProgramInfoLog(p, sizeof log, nullptr, log);
  LOGE("space warp shader: %s", log);
  glDeleteProgram(p);
  return 0;
}

GLuint Texture(GLenum format, int w, int h) {
  GLuint t = 0;
  glGenTextures(1, &t);
  glBindTexture(GL_TEXTURE_2D, t);
  glTexStorage2D(GL_TEXTURE_2D, 1, format, w, h);
  return t;
}

void Use(GLuint program, int unit, const char* name, GLuint texture) {
  glActiveTexture(GL_TEXTURE0 + GLenum(unit));
  glBindTexture(GL_TEXTURE_2D, texture);
  glUniform1i(glGetUniformLocation(program, name), unit);
}

bool Acquire(XrSwapchain sc, uint32_t* index) {
  XrSwapchainImageAcquireInfo ai{XR_TYPE_SWAPCHAIN_IMAGE_ACQUIRE_INFO};
  if (XR_FAILED(xrAcquireSwapchainImage(sc, &ai, index))) return false;
  XrSwapchainImageWaitInfo wi{XR_TYPE_SWAPCHAIN_IMAGE_WAIT_INFO};
  wi.timeout = XR_INFINITE_DURATION;
  return XR_SUCCEEDED(xrWaitSwapchainImage(sc, &wi));
}

void Release(XrSwapchain sc) {
  XrSwapchainImageReleaseInfo ri{XR_TYPE_SWAPCHAIN_IMAGE_RELEASE_INFO};
  xrReleaseSwapchainImage(sc, &ri);
}

}  // namespace

bool SpaceWarp::FindMotionEstimation() {
  GLint n = 0;
  glGetIntegerv(GL_NUM_EXTENSIONS, &n);
  for (GLint i = 0; i < n; i++) {
    const char* e = reinterpret_cast<const char*>(glGetStringi(GL_EXTENSIONS, GLuint(i)));
    if (e && !std::strcmp(e, "GL_QCOM_motion_estimation"))
      estimate_ = reinterpret_cast<EstimateMotion>(eglGetProcAddress("glTexEstimateMotionQCOM"));
  }
  return estimate_ != nullptr;
}

void SpaceWarp::Fail(const char* why) {
  if (!failed_) LOGE("space warp off: %s", why);
  failed_ = true;
}

bool SpaceWarp::MakeTarget(XrSession session, Target& t, int64_t format, XrSwapchainUsageFlags usage) {
  XrSwapchainCreateInfo ci{XR_TYPE_SWAPCHAIN_CREATE_INFO};
  ci.usageFlags = usage | XR_SWAPCHAIN_USAGE_SAMPLED_BIT;
  ci.format = format;
  ci.width = uint32_t(width_);
  ci.height = uint32_t(height_);
  ci.sampleCount = ci.faceCount = ci.arraySize = ci.mipCount = 1;
  if (XR_FAILED(xrCreateSwapchain(session, &ci, &t.handle))) return false;
  uint32_t n = 0;
  xrEnumerateSwapchainImages(t.handle, 0, &n, nullptr);
  t.images.assign(n, {XR_TYPE_SWAPCHAIN_IMAGE_OPENGL_ES_KHR});
  return XR_SUCCEEDED(xrEnumerateSwapchainImages(t.handle, n, &n,
                                                 reinterpret_cast<XrSwapchainImageBaseHeader*>(t.images.data())));
}

bool SpaceWarp::Init(XrSession session) {
  glGetIntegerv(kSearchBlockX, &block_x_);
  glGetIntegerv(kSearchBlockY, &block_y_);
  if (block_x_ < 1 || block_y_ < 1 || block_x_ > 64 || block_y_ > 64) return false;
  luma_w_ = kLumaSize / block_x_ * block_x_;   // whole blocks, or the search refuses
  luma_h_ = kLumaSize / block_y_ * block_y_;
  luma_program_ = Program(kLumaFs);
  align_program_ = Program(kAlignFs);
  motion_program_ = Program(kMotionFs);
  if (!luma_program_ || !align_program_ || !motion_program_) return false;
  glGenFramebuffers(1, &fbo_);
  glGenVertexArrays(1, &vao_);
  glGenSamplers(1, &sampler_);
  glSamplerParameteri(sampler_, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
  glSamplerParameteri(sampler_, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
  glSamplerParameteri(sampler_, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
  glSamplerParameteri(sampler_, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
  aligned_ = Texture(GL_R8, luma_w_, luma_h_);
  vectors_ = Texture(GL_RGBA16F, luma_w_ / block_x_, luma_h_ / block_y_);
  if (own_) {
    width_ = luma_w_ / block_x_;
    height_ = luma_h_ / block_y_;
    for (Eye& e : eye_) {
      for (GLuint& t : e.luma) t = Texture(GL_R8, luma_w_, luma_h_);
      e.moves = Texture(GL_RGBA16F, width_, height_);
      glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
      glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
      glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
      glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    }
    LOGI("space warp: made by NewLink, moves %dx%d, measured on %dx%d pictures", width_, height_, luma_w_, luma_h_);
    return true;
  }
  uint32_t n = 0;
  xrEnumerateSwapchainFormats(session, 0, &n, nullptr);
  std::vector<int64_t> formats(n);
  xrEnumerateSwapchainFormats(session, n, &n, formats.data());
  int64_t depth = 0;
  for (int64_t f : {int64_t(GL_DEPTH_COMPONENT24), int64_t(GL_DEPTH24_STENCIL8), int64_t(GL_DEPTH_COMPONENT16)})
    if (!depth && std::find(formats.begin(), formats.end(), f) != formats.end()) depth = f;
  if (!depth || std::find(formats.begin(), formats.end(), int64_t(GL_RGBA16F)) == formats.end()) return false;
  for (Eye& e : eye_) {
    for (GLuint& t : e.luma) t = Texture(GL_R8, luma_w_, luma_h_);
    if (!MakeTarget(session, e.motion, GL_RGBA16F, XR_SWAPCHAIN_USAGE_COLOR_ATTACHMENT_BIT) ||
        !MakeTarget(session, e.depth, depth, XR_SWAPCHAIN_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT))
      return false;
    e.info.motionVectorSubImage.swapchain = e.motion.handle;
    e.info.motionVectorSubImage.imageRect = {{0, 0}, {width_, height_}};
    e.info.depthSubImage.swapchain = e.depth.handle;
    e.info.depthSubImage.imageRect = {{0, 0}, {width_, height_}};
    // The game's own moves (stick, teleport) are not known here: they are in the measured vectors.
    e.info.appSpaceDeltaPose.orientation.w = 1;
    e.info.minDepth = 0;
    e.info.maxDepth = 1;
    e.info.nearZ = kNear;
    e.info.farZ = INFINITY;
  }
  LOGI("space warp: motion vectors %dx%d, measured on %dx%d pictures by blocks of %dx%d", width_, height_, luma_w_,
       luma_h_, block_x_, block_y_);
  return true;
}

void SpaceWarp::DrawTo(GLuint texture, int w, int h) {
  glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, texture, 0);
  glViewport(0, 0, w, h);
  glDrawArrays(GL_TRIANGLES, 0, 3);
}

void SpaceWarp::Update(XrSession session, int eye, GLuint picture, const nlw::PictureView& view, int64_t pose_ns,
                       int64_t frame_ns) {
  if (!usable()) return;
  if (!ready_) {
    ready_ = Init(session);
    if (!ready_) return Fail("the headset refused its textures or swapchains");
  }
  if (!checked_)
    while (glGetError() != GL_NO_ERROR) {}
  Eye& e = eye_[eye];
  const nlw::PictureView last = e.view;
  const int64_t gap = pose_ns - e.pose_ns;
  if (std::memcmp(last.tan, view.tan, sizeof view.tan) || (pose_ns > 0 && e.pose_ns > 0 && (gap < 0 || gap > kMaxGapNs)))
    e.pictures = 0;
  e.now ^= 1;
  e.view = view;
  e.pose_ns = pose_ns;
  e.pictures = std::min(2, e.pictures + 1);

  glBindVertexArray(vao_);
  glBindFramebuffer(GL_FRAMEBUFFER, fbo_);
  for (GLuint u = 0; u < 3; u++) glBindSampler(u, sampler_);
  const float px[2] = {1.0f / float(luma_w_), 1.0f / float(luma_h_)};
  glUseProgram(luma_program_);
  Use(luma_program_, 0, "tex", picture);
  glUniform2fv(glGetUniformLocation(luma_program_, "px"), 1, px);
  DrawTo(e.luma[e.now], luma_w_, luma_h_);

  e.pending = e.pictures == 2;
  if (e.pending) {
    e.before = nlw::PreviousFromCurrent(view, last);
    e.scale = nlw::MotionScale(gap, frame_ns);
  }
  Restore();
  if (!own_ || eye == 0) Measure(eye);
}

void SpaceWarp::Restore() {
  for (GLuint u = 0; u < 3; u++) glBindSampler(u, 0);
  glActiveTexture(GL_TEXTURE0);
  glBindFramebuffer(GL_FRAMEBUFFER, 0);
}

void SpaceWarp::Measure(int eye) {
  Eye& e = eye_[eye];
  if (!usable() || !e.pending) return;
  e.pending = false;
  glBindVertexArray(vao_);
  glBindFramebuffer(GL_FRAMEBUFFER, fbo_);
  for (GLuint u = 0; u < 3; u++) glBindSampler(u, sampler_);
  const float px[2] = {1.0f / float(luma_w_), 1.0f / float(luma_h_)};
  glUseProgram(align_program_);
  Use(align_program_, 0, "tex", e.luma[e.now ^ 1]);
  glUniformMatrix3fv(glGetUniformLocation(align_program_, "before"), 1, GL_FALSE, e.before.data());
  DrawTo(aligned_, luma_w_, luma_h_);
  glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, 0, 0);
  // From the current picture to the previous one: a vector per block of the current picture, where it is needed.
  estimate_(e.luma[e.now], aligned_, vectors_);

  uint32_t mi = 0, di = 0;
  if (!own_ && (!Acquire(e.motion.handle, &mi) || !Acquire(e.depth.handle, &di))) {
    Fail("its swapchains gave no image");
    return Restore();
  }
  glUseProgram(motion_program_);
  Use(motion_program_, 0, "vectors", vectors_);
  Use(motion_program_, 1, "now", e.luma[e.now]);
  Use(motion_program_, 2, "aligned", aligned_);
  glUniformMatrix3fv(glGetUniformLocation(motion_program_, "before"), 1, GL_FALSE, e.before.data());
  glUniform2fv(glGetUniformLocation(motion_program_, "px"), 1, px);
  glUniform2f(glGetUniformLocation(motion_program_, "block"), px[0] * float(block_x_), px[1] * float(block_y_));
  glUniform1f(glGetUniformLocation(motion_program_, "scale"), e.scale);
  glUniform1i(glGetUniformLocation(motion_program_, "own"), own_);
  if (!own_) {
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_TEXTURE_2D, e.depth.images[di].image, 0);
    glClearDepthf(1.0f - kNear / kDistance);   // depth of kDistance between kNear and infinity
    glClear(GL_DEPTH_BUFFER_BIT);
    glClearDepthf(1);
  }
  DrawTo(own_ ? e.moves : e.motion.images[mi].image, width_, height_);
  if (!checked_) {
    if (glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) Fail("incomplete framebuffer");
    if (const GLenum err = glGetError()) Fail(("OpenGL error " + std::to_string(err)).c_str());
    checked_ = true;
  }
  if (!own_) {
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_TEXTURE_2D, 0, 0);
    Release(e.motion.handle);
    Release(e.depth.handle);
  }
  Restore();
}

GLuint SpaceWarp::Moves(int eye) const {
  return own_ && usable() && eye_[eye].pictures == 2 && !eye_[eye].pending ? eye_[eye].moves : 0;
}

const XrCompositionLayerSpaceWarpInfoFB* SpaceWarp::Info(int eye, bool repeated) {
  // Both eyes or none.
  if (own_ || !usable() || eye_[0].pictures < 2 || eye_[1].pictures < 2) return nullptr;
  Eye& e = eye_[eye];
  e.info.layerFlags = repeated ? XR_COMPOSITION_LAYER_SPACE_WARP_INFO_FRAME_SKIP_BIT_FB : 0;
  return &e.info;
}

void SpaceWarp::Shutdown() {   // the GL objects go with the context
  for (Eye& e : eye_)
    for (Target* t : {&e.motion, &e.depth}) {
      if (t->handle) xrDestroySwapchain(t->handle);
      *t = Target{};
    }
}
