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
// The pictures are compared at about this size: an 8-pixel block is then a little over a degree, and the search stays cheap.
constexpr int kLumaSize = 640;
// The search only finds small moves (under about 15 pixels on an Adreno 650), and a stick turn makes larger ones. It is
// first done on pictures this many times smaller, for the turn of the whole picture.
constexpr int kCoarse = 4;
// No depth is streamed: everything is said to be this far (metres). Far enough that the runtime's own correction for a
// moving head does nothing visible, as without space warp, but not at the far plane, which means "nothing drawn here" and
// would make the runtime ignore our vectors.
constexpr float kDistance = 20.0f, kNear = 0.1f;
// Older than this, the previous picture says nothing about the motion now (a pause, a loading screen).
constexpr int64_t kMaxGapNs = 250'000'000;
constexpr GLuint kUnits = 5;   // texture units used
constexpr int kFitBlocks = 16;   // blocks per side the picture's turn is found from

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
uniform bool again;   // from a picture already in brightness
in vec2 uv;
out float luma;
void main() {
  vec2 o = px * 0.25;
  vec3 c = texture(tex, uv + o).rgb + texture(tex, uv - o).rgb + texture(tex, uv + vec2(o.x, -o.y)).rgb +
           texture(tex, uv + vec2(-o.x, o.y)).rgb;
  luma = again ? c.r * 0.25 : sqrt(dot(c * 0.25, vec3(0.2126, 0.7152, 0.0722)));
})";

// In the shaders below, a "flow" is where the content of a point was in the previous picture, once that one is turned to
// the current head pose: an offset in uv, and how far it can be trusted.
//
// The turn a game gives the whole picture (the stick) is a rotation vector in the current eye's axes: the content of
// direction d was in direction Turn(w, d).
#define TURN R"(
uniform vec4 tan4;   // PictureView::tan
vec3 Direction(vec2 at) { return vec3(mix(tan4.x, tan4.y, at.x), mix(tan4.w, tan4.z, at.y), -1.0); }
vec2 Place(vec3 d) { return (d.xy / max(-d.z, 1e-3) - tan4.xw) / (tan4.yz - tan4.xw); }
vec3 Turn(vec3 w, vec3 d) {
  float a = length(w);
  if (a < 1e-6) return d;
  vec3 u = w / a;
  return d * cos(a) + cross(u, d) * sin(a) + u * dot(u, d) * (1.0 - cos(a));
}
)"

// Median of the 3 x 3 blocks around, x and y apart: a block that matched the wrong place does not tear a hole in the picture.
#define MEDIAN R"(
void Order(inout vec2 a, inout vec2 b) { vec2 t = min(a, b); b = max(a, b); a = t; }
vec2 Median(highp sampler2D of, vec2 uv, vec2 block) {
  vec2 v[9];
  for (int i = 0; i < 9; i++) v[i] = texture(of, uv + vec2(float(i % 3 - 1), float(i / 3 - 1)) * block).xy;
  Order(v[1], v[2]); Order(v[4], v[5]); Order(v[7], v[8]);
  Order(v[0], v[1]); Order(v[3], v[4]); Order(v[6], v[7]);
  Order(v[1], v[2]); Order(v[4], v[5]); Order(v[7], v[8]);
  Order(v[0], v[3]); Order(v[5], v[8]); Order(v[4], v[7]);
  Order(v[3], v[6]); Order(v[1], v[4]); Order(v[2], v[5]);
  Order(v[4], v[7]); Order(v[4], v[2]); Order(v[6], v[4]);
  Order(v[4], v[2]);
  return v[4];
}
)"

// The previous picture moved by the flow found so far: what is left to find is small.
const char* kAlignFs = R"(#version 300 es
precision highp float;
uniform sampler2D tex;
uniform highp sampler2D flow;
uniform mat3 before;   // nlw::PreviousFromCurrent
in vec2 uv;
out float luma;
void main() {
  vec3 p = before * vec3((uv + texture(flow, uv).xy) * 2.0 - 1.0, 1.0);
  luma = p.z > 0.0 ? texture(tex, p.xy / p.z * 0.5 + 0.5).r : 0.0;
})";

// The flow each block's vector gives, trusted where the block has detail and matches there.
const char* kTrustFs = R"(#version 300 es
precision highp float;
uniform highp sampler2D vectors;
uniform highp sampler2D flow;   // taken out of `aligned`
uniform sampler2D now;
uniform sampler2D aligned;
uniform vec2 px;
uniform float blocks;   // kFitBlocks
out vec4 trust;
void main() {
  ivec2 size = textureSize(vectors, 0), t = ivec2(gl_FragCoord.xy / blocks * vec2(size));
  vec2 uv = (vec2(t) + 0.5) / vec2(size), v = texelFetch(vectors, t, 0).xy * px;
  float c[16], mean = 0.0, detail = 0.0, off = 0.0;
  for (int i = 0; i < 16; i++) {
    vec2 o = (vec2(float(i & 3), float(i >> 2)) * 2.0 - 3.0) * px;
    c[i] = texture(now, uv + o).r;
    mean += c[i] / 16.0;
    off += abs(c[i] - texture(aligned, uv + v + o).r);
  }
  for (int i = 0; i < 16; i++) detail += abs(c[i] - mean);
  vec2 there = abs(uv + v - 0.5);
  float inside = max(there.x, there.y) < 0.49 ? 1.0 : 0.0;
  float match = 1.0 - smoothstep(0.3, 0.7, off / max(detail, 1e-3));
  trust = vec4(texture(flow, uv + v).xy + v, inside * match * smoothstep(0.15, 0.5, detail), 0.0);
})";

// The rotation most of those flows agree on: least squares, again and again with less weight for what does not follow
// (hands, menus). None when too few agree: a cut, a snap turn.
const char* kFitFs = R"(#version 300 es
precision highp float;
uniform highp sampler2D trust;
uniform highp sampler2D turn;   // to start from
uniform float unit;             // tangent of a pixel of the compared pictures
out vec4 found;
)" TURN R"(
uniform ivec2 grid;             // blocks of the compared pictures
void main() {
  vec4 so_far = texelFetch(turn, ivec2(0), 0);
  int n = textureSize(trust, 0).x;
  vec2 span = tan4.yz - tan4.xw;
  vec3 w = so_far.xyz;
  float agree = 0.0, all = 0.0, reach = so_far.w > 0.0 ? 4.0 : 24.0;
  int passes = so_far.w > 0.0 ? 2 : 6;   // the second time it is nearly there
  for (int pass = 0; pass < passes; pass++) {
    mat3 a = mat3(1e-6);
    vec3 b = vec3(0.0);
    agree = all = 0.0;
    for (int i = 0; i < n * n; i++) {
      ivec2 t = ivec2(i % n, i / n);
      vec4 m = texelFetch(trust, t, 0);
      if (m.z <= 0.0) continue;
      vec2 at = (floor((vec2(t) + 0.5) / float(n) * vec2(grid)) + 0.5) / vec2(grid);
      vec2 left = (at + m.xy - Place(Turn(w, Direction(at)))) * span, p = tan4.xw + at * span, off = left / (unit * reach);
      // What a small rotation does on the tangent plane, for the direction (p, -1).
      vec3 jx = vec3(p.x * p.y, -1.0 - p.x * p.x, -p.y), jy = vec3(1.0 + p.y * p.y, -p.x * p.y, p.x);
      float k = 1.0 / (1.0 + dot(off, off));
      k *= k * m.z;
      all += m.z;
      agree += k;
      a += k * (outerProduct(jx, jx) + outerProduct(jy, jy));
      b += k * (jx * left.x + jy * left.y);
    }
    w += inverse(a) * b;
    reach = max(reach * 0.55, 1.5);
  }
  bool good = all > float(n * n) * 0.02 && agree > all * 0.3;
  found = good ? vec4(w, 1.0) : so_far;
})";

// The flow of each block: what the blocks around it said (`flow`), or its own vector, the picture's turn or no motion at
// all where one of these explains the picture clearly better.
const char* kChooseFs = R"(#version 300 es
precision highp float;
uniform highp sampler2D vectors;
uniform highp sampler2D flow;    // taken out of the pictures `vectors` compares
uniform highp sampler2D turn;
uniform sampler2D now;
uniform sampler2D last;    // the previous picture as it was
uniform mat3 before;
uniform vec2 px;       // size of a pixel of the compared pictures in uv
uniform vec2 block;    // size of a search block in uv
uniform bool first;    // the small pictures: no flow yet
in vec2 uv;
out vec4 chosen;
)" TURN R"(
)" MEDIAN R"(
float c[16];
vec2 Offset(int i) { return (vec2(float(i & 3), float(i >> 2)) * 3.0 - 4.5) * px; }   // over the block and a little around
float Miss(vec2 from) {   // how badly `from` explains the block; as bad as can be outside the previous picture
  vec2 e = abs(from - 0.5);
  if (max(e.x, e.y) > 0.5) return 16.0;
  float off = 0.0;
  for (int i = 0; i < 16; i++) {
    vec3 p = before * vec3((from + Offset(i)) * 2.0 - 1.0, 1.0);
    off += abs(c[i] - texture(last, p.xy / p.z * 0.5 + 0.5).r);
  }
  return off;
}

void main() {
  float mean = 0.0, detail = 0.0;
  for (int i = 0; i < 16; i++) mean += (c[i] = texture(now, uv + Offset(i)).r) / 16.0;
  for (int i = 0; i < 16; i++) detail += abs(c[i] - mean);
  vec2 around = uv + texture(flow, uv).xy, whole = Place(Turn(texelFetch(turn, ivec2(0), 0).xyz, Direction(uv)));
  // The start: the blocks around when they said something, but the whole picture's turn when it says about the same.
  bool same = first || distance(around, whole) < 6.0 * px.x;
  vec2 from = same ? whole : around;
  float best = Miss(from), margin = first ? 0.02 : 0.03;
  // Each next one has to be clearly better. Not looked at when none can be, which is most blocks, nor outside the previous
  // picture, where there is nothing to compare.
  if (best * 0.8 > margin && best < 16.0) {
    vec2 v = Median(vectors, uv, block) * px;
    vec2 option[3];
    option[0] = same ? around : whole;
    option[1] = uv + v + texture(flow, uv + v).xy;
    option[2] = uv;
    for (int i = 0; i < 3; i++) {
      float miss = Miss(option[i]);
      if (miss < best * 0.8 - margin) { best = miss; from = option[i]; }
    }
  }
  chosen = vec4(from - uv, smoothstep(0.04, 0.2, detail) * (1.0 - smoothstep(0.3, 0.8, best / max(detail, 1e-3))), 0.0);
})";

// The small pictures' flow made whole: a plain wall says nothing, it goes with what is around it, and with the turn of the
// whole picture where nothing is.
const char* kFillFs = R"(#version 300 es
precision highp float;
uniform highp sampler2D chosen;
uniform highp sampler2D turn;
in vec2 uv;
out vec4 flow;
)" TURN R"(
vec2 Whole(vec2 at) { return Place(Turn(texelFetch(turn, ivec2(0), 0).xyz, Direction(at))) - at; }
void main() {
  ivec2 size = textureSize(chosen, 0), at = ivec2(gl_FragCoord.xy);
  vec3 sum = vec3(0.0, 0.0, 0.1);
  for (int y = -4; y <= 4; y++)
    for (int x = -4; x <= 4; x++) {
      ivec2 t = at + ivec2(x, y);
      if (any(lessThan(t, ivec2(0))) || any(greaterThanEqual(t, size))) continue;
      vec4 m = texelFetch(chosen, t, 0);
      float w = m.z * exp(-1.5 * float(x * x + y * y));   // its own flow when it has one
      w += m.z * 0.02 * exp(-0.12 * float(x * x + y * y));
      sum += vec3(m.xy - Whole((vec2(t) + 0.5) / vec2(size)), 1.0) * w;
    }
  flow = vec4(Whole(uv) + sum.xy / sum.z, 0.0, 0.0);
})";

// The flow to what XR_FB_space_warp wants: current minus previous position of the same point, in NDC, the head's turn
// included.
const char* kMotionFs = R"(#version 300 es
precision highp float;
uniform highp sampler2D chosen;
uniform mat3 before;
uniform float scale;   // nlw::MotionScale
uniform bool own;      // for NewLink's own grid: only what moved in the game, and which way it goes on
in vec2 uv;
out vec4 motion;
)" MEDIAN R"(
void main() {
  vec2 went = Median(chosen, uv, 1.0 / vec2(textureSize(chosen, 0))) * scale * 2.0;
  if (own) {
    motion = vec4(-went, 0.0, 0.0);
    return;
  }
  vec2 at = uv * 2.0 - 1.0;
  vec3 p = before * vec3(at + went, 1.0);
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
  luma_w_ = kLumaSize / kCoarse / block_x_ * block_x_ * kCoarse;   // whole blocks at both sizes, or the search refuses
  luma_h_ = kLumaSize / kCoarse / block_y_ * block_y_ * kCoarse;
  luma_program_ = Program(kLumaFs);
  align_program_ = Program(kAlignFs);
  trust_program_ = Program(kTrustFs);
  fit_program_ = Program(kFitFs);
  choose_program_ = Program(kChooseFs);
  fill_program_ = Program(kFillFs);
  motion_program_ = Program(kMotionFs);
  if (!luma_program_ || !align_program_ || !trust_program_ || !fit_program_ || !choose_program_ ||
      !fill_program_ || !motion_program_)
    return false;
  glGenFramebuffers(1, &fbo_);
  glGenVertexArrays(1, &vao_);
  glGenSamplers(1, &sampler_);
  glSamplerParameteri(sampler_, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
  glSamplerParameteri(sampler_, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
  glSamplerParameteri(sampler_, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
  glSamplerParameteri(sampler_, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
  for (int c = 0; c < 2; c++) {
    const int w = luma_w_ / (c ? kCoarse : 1), h = luma_h_ / (c ? kCoarse : 1);
    aligned_[c] = Texture(GL_R8, w, h);
    vectors_[c] = Texture(GL_RGBA16F, w / block_x_, h / block_y_);
    if (c) chosen_ = Texture(GL_RGBA16F, w / block_x_, h / block_y_);
    else for (Eye& e : eye_) e.chosen = Texture(GL_RGBA16F, w / block_x_, h / block_y_);
    flow_[c] = Texture(GL_RGBA16F, c ? 1 : luma_w_ / kCoarse / block_x_, c ? 1 : luma_h_ / kCoarse / block_y_);
  }
  trust_ = Texture(GL_RGBA16F, kFitBlocks, kFitBlocks);
  for (GLuint& t : turn_) t = Texture(GL_RGBA16F, 1, 1);
  for (Eye& e : eye_)
    for (int i = 0; i < 2; i++) {
      e.luma[i] = Texture(GL_R8, luma_w_, luma_h_);
      e.small[i] = Texture(GL_R8, luma_w_ / kCoarse, luma_h_ / kCoarse);
    }
  if (own_) {
    width_ = luma_w_ / block_x_;
    height_ = luma_h_ / block_y_;
    for (Eye& e : eye_) {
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
  for (GLuint u = 0; u < kUnits; u++) glBindSampler(u, sampler_);
  const float px[2] = {1.0f / float(luma_w_), 1.0f / float(luma_h_)};
  glUseProgram(luma_program_);
  Use(luma_program_, 0, "tex", picture);
  glUniform2fv(glGetUniformLocation(luma_program_, "px"), 1, px);
  glUniform1i(glGetUniformLocation(luma_program_, "again"), 0);
  DrawTo(e.luma[e.now], luma_w_, luma_h_);
  Use(luma_program_, 0, "tex", e.luma[e.now]);   // four samples between pixels: the mean of 4 x 4
  glUniform2f(glGetUniformLocation(luma_program_, "px"), px[0] * kCoarse, px[1] * kCoarse);
  glUniform1i(glGetUniformLocation(luma_program_, "again"), 1);
  DrawTo(e.small[e.now], luma_w_ / kCoarse, luma_h_ / kCoarse);

  e.pending = e.pictures == 2;
  if (!e.pending) e.known = false;
  if (eye == 0) turn_eye_ ^= 1;
  if (e.pending) {
    e.before = nlw::PreviousFromCurrent(view, last);
    e.scale = nlw::MotionScale(gap, frame_ns);
  }
  Restore();
  if (!own_ || eye == 0) Measure(eye);
}

void SpaceWarp::Restore() {
  for (GLuint u = 0; u < kUnits; u++) glBindSampler(u, 0);
  glActiveTexture(GL_TEXTURE0);
  glBindFramebuffer(GL_FRAMEBUFFER, 0);
}

// The runtime wants both eyes' motion with each picture. Measuring both took 14.7 ms on a PICO 4 Pro (tools/
// space_warp_gpu_test, a Quest Pro's kind of GPU), of the 16.7 there are at 120 Hz: they take turns, for 9.8. The other eye keeps the game's motion of the picture before; the head's turn is always this one's.
// shortcut: a stick turn reaches one eye a picture late, measure both if the seam shows and the GPU can take it.
void SpaceWarp::Measure(int eye) {
  Eye& e = eye_[eye];
  if (!usable() || !e.pending) return;
  e.pending = false;
  glBindVertexArray(vao_);
  glBindFramebuffer(GL_FRAMEBUFFER, fbo_);
  for (GLuint u = 0; u < kUnits; u++) glBindSampler(u, sampler_);
  const float* t = e.view.tan;
  const auto set = [&](GLuint program) {
    glUniformMatrix3fv(glGetUniformLocation(program, "before"), 1, GL_FALSE, e.before.data());
    glUniform4fv(glGetUniformLocation(program, "tan4"), 1, t);
  };
  const bool measure = own_ || !e.known || eye == turn_eye_;
  e.known = true;
  if (measure) e.chosen_scale = e.scale;
  glClearColor(0, 0, 0, 0);
  for (GLuint none : {turn_[0], flow_[1]}) {
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, none, 0);
    glClear(GL_COLOR_BUFFER_BIT);
  }
  for (int c = 1; measure && c >= 0; c--) {   // the small pictures, then the others with the flow found taken out
    const int w = luma_w_ / (c ? kCoarse : 1), h = luma_h_ / (c ? kCoarse : 1), bw = w / block_x_, bh = h / block_y_;
    const GLuint now = c ? e.small[e.now] : e.luma[e.now], last = c ? e.small[e.now ^ 1] : e.luma[e.now ^ 1];
    const GLuint so_far = turn_[c ? 0 : 1], found = turn_[c ? 1 : 2];
    const float px[2] = {1.0f / float(w), 1.0f / float(h)};
    glUseProgram(align_program_);
    Use(align_program_, 0, "tex", last);
    Use(align_program_, 1, "flow", flow_[c]);
    set(align_program_);
    DrawTo(aligned_[c], w, h);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, 0, 0);
    // From the current picture to the previous one: a vector per block of the current picture, where it is needed.
    estimate_(now, aligned_[c], vectors_[c]);
    glUseProgram(trust_program_);
    Use(trust_program_, 0, "vectors", vectors_[c]);
    Use(trust_program_, 1, "flow", flow_[c]);
    Use(trust_program_, 2, "now", now);
    Use(trust_program_, 3, "aligned", aligned_[c]);
    glUniform2fv(glGetUniformLocation(trust_program_, "px"), 1, px);
    glUniform1f(glGetUniformLocation(trust_program_, "blocks"), float(kFitBlocks));
    DrawTo(trust_, kFitBlocks, kFitBlocks);
    glUseProgram(fit_program_);
    Use(fit_program_, 0, "trust", trust_);
    glUniform2i(glGetUniformLocation(fit_program_, "grid"), bw, bh);
    Use(fit_program_, 1, "turn", so_far);
    set(fit_program_);
    glUniform1f(glGetUniformLocation(fit_program_, "unit"), (t[1] - t[0]) / float(w));
    DrawTo(found, 1, 1);
    glUseProgram(choose_program_);
    Use(choose_program_, 0, "vectors", vectors_[c]);
    Use(choose_program_, 1, "flow", flow_[c]);
    Use(choose_program_, 2, "turn", found);
    Use(choose_program_, 3, "now", now);
    Use(choose_program_, 4, "last", last);
    set(choose_program_);
    glUniform2fv(glGetUniformLocation(choose_program_, "px"), 1, px);
    glUniform1i(glGetUniformLocation(choose_program_, "first"), c);
    glUniform2f(glGetUniformLocation(choose_program_, "block"), 1.0f / float(bw), 1.0f / float(bh));
    DrawTo(c ? chosen_ : e.chosen, bw, bh);
    if (!c) break;
    glUseProgram(fill_program_);
    Use(fill_program_, 0, "chosen", chosen_);
    Use(fill_program_, 1, "turn", found);
    set(fill_program_);
    DrawTo(flow_[0], bw, bh);
  }

  uint32_t mi = 0, di = 0;
  if (!own_ && (!Acquire(e.motion.handle, &mi) || !Acquire(e.depth.handle, &di))) {
    Fail("its swapchains gave no image");
    return Restore();
  }
  glUseProgram(motion_program_);
  Use(motion_program_, 0, "chosen", e.chosen);
  glUniformMatrix3fv(glGetUniformLocation(motion_program_, "before"), 1, GL_FALSE, e.before.data());
  glUniform1f(glGetUniformLocation(motion_program_, "scale"), e.chosen_scale);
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
