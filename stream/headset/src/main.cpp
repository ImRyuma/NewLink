// NewLink headset app (prototype): receives the PC's video stream (one hardware-decoded picture per eye), shows it
// with OpenXR at the pose it was rendered with (the runtime reprojects it to the current head pose), and sends the
// head and controller tracking back to the PC. Native activity, OpenGL ES 3, no Java code.
#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <GLES3/gl3.h>
#include <GLES2/gl2ext.h>  // after gl3.h, which defines the GL types
#include <android/hardware_buffer.h>
#include <android/log.h>
#include <android_native_app_glue.h>
#include <jni.h>
#include <sys/system_properties.h>

#define XR_USE_PLATFORM_ANDROID
#define XR_USE_GRAPHICS_API_OPENGL_ES
#include <openxr/openxr.h>
#include <openxr/openxr_platform.h>

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cstddef>
#include <cstdlib>
#include <cmath>
#include <cstring>
#include <strings.h>
#include <unistd.h>
#include <ctime>
#include <map>
#include <mutex>
#include <string>
#include <vector>

#include "audio.h"
#include "body_face.h"
#include "hand_pointer.h"
#include "capsense.h"
#include "chroma_key.h"
#include "control.h"
#include "menu_settings.h"
#include "motion.h"
#include "telemetry.h"
#include "wifi_lock.h"
#include "decoder.h"
#include "../../src/fovea.h"
#include "../../src/oval_warp.h"
#include "net.h"
#include "panel.h"
#include "passthrough.h"
#include "links.h"
#include "scene.h"
#include "shared.h"
#include "space_warp.h"
#include "xr_vendor.h"

#define LOGI(...) __android_log_print(ANDROID_LOG_INFO, "NewLink", __VA_ARGS__)
#define LOGE(...) __android_log_print(ANDROID_LOG_ERROR, "NewLink", __VA_ARGS__)

namespace {

bool XrOk(XrResult r, const char* what) {
  if (XR_SUCCEEDED(r)) return true;
  LOGE("%s failed: %d", what, int(r));
  return false;
}

int64_t NowNs() {
  timespec ts;
  clock_gettime(CLOCK_MONOTONIC, &ts);
  return int64_t(ts.tv_sec) * 1000000000 + ts.tv_nsec;
}

// Pose helpers (quaternion x y z w).
XrQuaternionf Mul(const XrQuaternionf& a, const XrQuaternionf& b) {
  return {a.w * b.x + a.x * b.w + a.y * b.z - a.z * b.y, a.w * b.y - a.x * b.z + a.y * b.w + a.z * b.x,
          a.w * b.z + a.x * b.y - a.y * b.x + a.z * b.w, a.w * b.w - a.x * b.x - a.y * b.y - a.z * b.z};
}
XrVector3f Rotate(const XrQuaternionf& q, const XrVector3f& v) {
  XrQuaternionf p{v.x, v.y, v.z, 0}, c{-q.x, -q.y, -q.z, q.w};
  XrQuaternionf r = Mul(Mul(q, p), c);
  return {r.x, r.y, r.z};
}
// HTC's runtime puts the grip 3.2 cm lower on the handle than its WebXR model, which the VIVE mesh comes from; same place
// as in SteamVR (GripToTouchPose in stream/driver/server.cpp).
constexpr XrPosef kViveGripFix{{0, 0, 0, 1}, {0, -0.002f, -0.032f}};
XrPosef Compose(const XrPosef& a, const XrPosef& b) {  // b expressed in a's frame
  XrVector3f t = Rotate(a.orientation, b.position);
  return {Mul(a.orientation, b.orientation), {a.position.x + t.x, a.position.y + t.y, a.position.z + t.z}};
}
// The controllers' models (assets/controllers) for a headset model (ro.product.model), chosen as the driver chooses
// its render models (LookOf, stream/driver/driver.cpp): unknown headsets are taken for PICO.
const char* ControllerModel(std::string m) {
  for (char& c : m) c = char(std::tolower((unsigned char)c));
  auto has = [&](const char* s) { return m.find(s) != std::string::npos; };
  if (has("vive") || has("htc")) return "htc-vive-focus-3";
  if (has("quest") || has("oculus") || has("meta")) {
    if (has("pro")) return "meta-quest-touch-pro";
    if (has("quest 3") || has("quest3")) return "meta-quest-touch-plus";   // 3 and 3S
    if (has("quest 2") || has("quest2")) return "oculus-touch-v3";
    return "oculus-touch-v2";   // Quest 1
  }
  return has("ultra") ? "pico-4u" : "pico-4";
}
void PutPose(float* out, const XrPosef& p) {
  out[0] = p.orientation.x; out[1] = p.orientation.y; out[2] = p.orientation.z; out[3] = p.orientation.w;
  out[4] = p.position.x; out[5] = p.position.y; out[6] = p.position.z;
}
XrPosef GetPose(const float* in) { return {{in[0], in[1], in[2], in[3]}, {in[4], in[5], in[6]}}; }

// How far the shader's sharpened edges may overshoot the range of their four neighbours, times that range. 0 clamps
// them inside it (no halo, but fine detail barely gains contrast); a quarter was the sharpest without visible halos.
constexpr float kSharpOvershoot = 0.25f;
// PICO protects its face and eye data with these (dangerous, asked like the microphone); other headsets ignore them.
constexpr const char* kPicoFacePermission = "com.picovr.permission.FACE_TRACKING";
constexpr const char* kPicoEyePermission = "com.picovr.permission.EYE_TRACKING";
// Meta's (Quest Pro face cameras and eye tracker), runtime permissions too.
constexpr const char* kMetaFacePermission = "com.oculus.permission.FACE_TRACKING";
constexpr const char* kMetaEyePermission = "com.oculus.permission.EYE_TRACKING";
constexpr const char* kAndroidXrEyePermission = "android.permission.EYE_TRACKING_FINE";
bool HasMicPermission(JNIEnv* env, jobject activity) { return HasPermission(env, activity, kMicPermission); }

// Edge compression is undone per vertex of a grid (uniform grid = n, n x n quads) instead of per pixel: the picture
// is then read at an interpolated position the GPU can fetch ahead (computed in the fragment shader, a dependent
// read). On a PICO 4 at 2048 px the app's GPU frame went from 5.4 to 2.2-4.9 ms (490 MHz), and PICO's runtime, which
// had dropped its super resolution most of the time above about 5 ms, kept it on (2026-12-18). The warp is smooth
// (its slope is continuous), so a 64 x 64 grid stays within a tenth of a pixel of it. grid = 0: one triangle.
// After #version and oval_warp.h's text (LinkVideo).
const char* kVs = R"(
uniform int grid;
uniform highp sampler2D moves;   // space_warp.h: this picture is shown again, moved on
uniform highp float ahead;       // 0: not moved
uniform highp vec4 warp;
uniform highp vec3 fovea;
uniform highp float oval;        // > 0: the round shape (oval_warp.h)
uniform highp vec4 part;         // foveated encoder (fovea.h): where the view lies in the decoded picture, scale and offset; 0: not used
uniform highp vec4 area;         // what is drawn of the view, corner and size (GL's y)
uniform highp vec2 used;         // the picture's share of the decoder's buffer (EyeVideo::used)
out highp vec2 uv;
out highp vec2 at;   // where uv lies in the decoded picture

// Where a point of the full picture lies in the edge-compressed picture, per axis, the centre zone at c
// (EdgeWarp::Forward).
highp float Warp1(highp float x, highp float c) {
  highp float h = warp.x, k = warp.y, e = fovea.z;
  highp float s = x < c ? -1.0 : 1.0;
  highp float q = (e * k - k) / (2.0 * ((s > 0.0 ? 1.0 - c : c) - h));
  highp float d = abs(x - c), t = max(d - h, 0.0);
  highp float g = k * min(d, h) + k * t + q * t * t;
  return (k * h + k * (c - h) * (1.0 + e) * 0.5 + s * g) * warp.w;
}
highp vec2 Warp(highp vec2 p) {
  if (oval > 0.5) {
    highp vec2 d = p - fovea.xy;
    return fovea.xy + d * OvalScale(d.x, d.y, fovea.x, fovea.y, warp.x, warp.y, fovea.z, 1.0 / warp.w, false);
  }
  return warp.y > 0.0 ? vec2(Warp1(p.x, fovea.x), Warp1(p.y, fovea.y)) : p;
}

void main() {
  highp vec2 p;
  if (grid == 0) {
    p = vec2(float((gl_VertexID << 1) & 2), float(gl_VertexID & 2));
  } else {
    int q = gl_VertexID / 6, v = gl_VertexID - q * 6;
    // Two triangles per quad: corners (0,0) (1,0) (0,1), then (1,0) (1,1) (0,1).
    int cx = (v == 1 || v == 3 || v == 4) ? 1 : 0, cy = (v == 2 || v == 4 || v == 5) ? 1 : 0;
    p = vec2(float(q - (q / grid) * grid + cx), float(q / grid + cy)) / float(grid);
  }
  p = area.xy + p * area.zw;
  uv = vec2(p.x, 1.0 - p.y);   // picture row 0 is the top, GL's y = 0 is the bottom
  at = (part.x > 0.0 ? uv * part.xy + part.zw : grid == 0 ? uv : Warp(uv)) * used;
  gl_Position = vec4(p * 2.0 - 1.0, 0.0, 1.0);
  if (ahead > 0.0 && all(greaterThan(p, vec2(0.0))) && all(lessThan(p, vec2(1.0))))   // the border stays: no gap
    gl_Position.xy += texture(moves, p).xy * ahead;
})";
// The decoded picture holds sRGB-encoded values and the swapchain is sRGB: decode to linear, the GPU re-encodes.
//
// Upscaling (when the PC encodes smaller than it renders): an edge-adaptive filter in the family of AMD FSR 1 (EASU)
// and Qualcomm SGSR, written for NewLink. Twelve picture pixels around the output point are weighted with a
// Lanczos-2 like kernel that is stretched along the local edge and kept narrow across it: edges stay sharp instead of
// the blur of a plain bilinear upscale, flat areas stay smooth, and the result is clamped to the four nearest pixels
// so the kernel's negative lobe does not ring.
// Built several times: without UPSCALE (one or five taps, mediump) and with it (twelve taps, highp positions). One program
// holding both paths cost three times the GPU time even when the upscaling branch was not taken. With KEY, for the
// chroma key, only once it is switched on.
const char* kFsHeader = "#version 300 es\n#extension GL_OES_EGL_image_external_essl3 : require\n";
const char* kFsBody = R"(
#ifdef UPSCALE
precision highp float;
#else
precision mediump float;
#endif
uniform samplerExternalOES tex;
uniform vec2 texel;    // size of one picture pixel in uv
uniform float sharp;   // 0: off; sharpening strength otherwise (0..1)
uniform float sharp_over;   // how far sharpened edges may overshoot their neighbours' range, times that range
// Edge compression (nl_protocol.h, EdgeWarp): h, k, q, 1 / r; k = 0 when the picture is not warped.
uniform highp vec4 warp;
// Its centre zone (foveated encoding, 0.5 0.5 otherwise) and the border density e.
uniform highp vec3 fovea;
uniform highp float oval;   // > 0: the round shape (oval_warp.h)
uniform float tint;   // test: > 0 tints the sharp centre zone green and outlines it (debug.newlink.fovea_tint)
uniform int color_mode;   // nl_protocol.h, ColorMode
uniform float saturation;  // saturated mode: factor on the HSV saturation (PICO's: 1.4)
// highp: at mediump (16-bit floats on Adreno) a coordinate between 0.5 and 1 moves in steps of 1/2048, a third of a
// pixel of a 1472 px picture and more than a pixel of a 2208 px one. Each screen pixel then sampled between two
// picture pixels, or skipped one: the whole picture came out blurred.
in highp vec2 uv;
in highp vec2 at;   // edge compression undone per vertex (kVs)
uniform highp vec4 disc;   // DISC, the foveated encoder's: its middle in the view, its sharp and its outer radius
out vec4 color;

#ifdef KEY
uniform vec3 key_rgb;
uniform vec4 key_ycc;     // Y, Cb, Cr, weight of Y
uniform vec2 key_range;
float KeyAlpha(vec3 c) {   // chroma_key.h, ChromaKey::Alpha
  float y = dot(c, vec3(0.299, 0.587, 0.114));
  vec3 d = vec3(y, 0.564 * (c.b - y), 0.713 * (c.r - y)) - key_ycc.xyz;
  return smoothstep(key_range.x, key_range.y, sqrt(dot(d * d, vec3(key_ycc.w, 1.0, 1.0))));
}
#endif

#ifdef UPSCALE
float Luma(vec3 c) { return dot(c, vec3(0.299, 0.587, 0.114)); }

// Lanczos-2 approximation on the squared distance (as in EASU). The window ends at d2 = 1 / lobe: lobe 0.5 keeps
// almost no negative lobe (soft), lobe 0.25 the full one (sharp).
float Kernel(float d2, float lobe) {
  d2 = min(d2, 1.0 / lobe);
  float a = 0.4 * d2 - 1.0, b = lobe * d2 - 1.0;
  return (25.0 / 16.0 * a * a - (25.0 / 16.0 - 1.0)) * (b * b);
}

vec3 Upscale() {
  vec2 src = at / texel - 0.5;           // position in picture pixels, pixel centres on integers
  vec2 base = floor(src), f = src - base;
  vec2 uv0 = (base + 0.5) * texel;
  // 4 x 4 neighbourhood without the corners: rows y = -1..2, columns x = -1..2.
  vec3 c[12];
  vec2 o[12];
  int k = 0;
  for (int y = -1; y <= 2; y++)
    for (int x = -1; x <= 2; x++) {
      if ((x == -1 || x == 2) && (y == -1 || y == 2)) continue;
      o[k] = vec2(float(x), float(y));
      c[k] = texture(tex, uv0 + o[k] * texel).rgb;
      k++;
    }
  // Index map: row -1: 0 (0,-1) 1 (1,-1); row 0: 2 (-1,0) 3 (0,0) 4 (1,0) 5 (2,0);
  //            row 1: 6 (-1,1) 7 (0,1) 8 (1,1) 9 (2,1); row 2: 10 (0,2) 11 (1,2).
  float l[12];
  for (int i = 0; i < 12; i++) l[i] = Luma(c[i]);
  // Luma gradient at the output point: central differences at the four nearest pixels, blended bilinearly.
  vec2 g00 = vec2(l[4] - l[2], l[7] - l[0]);
  vec2 g10 = vec2(l[5] - l[3], l[8] - l[1]);
  vec2 g01 = vec2(l[8] - l[6], l[10] - l[3]);
  vec2 g11 = vec2(l[9] - l[7], l[11] - l[4]);
  vec2 g = mix(mix(g00, g10, f.x), mix(g01, g11, f.x), f.y);
  float len = length(g);
  vec2 dir = len > 1e-4 ? g / len : vec2(1.0, 0.0);
  // Edge strength relative to the local contrast: 0 on flat areas, 1 on a clean edge.
  float mn = min(min(l[3], l[4]), min(l[7], l[8])), mx = max(max(l[3], l[4]), max(l[7], l[8]));
  float edge = clamp(len / max(mx - mn + 0.02, 0.04), 0.0, 1.0);
  edge *= edge;
  float stretch = 1.0 + edge;            // along the edge the kernel widens up to 2x
  float lobe = mix(0.5, mix(0.35, 0.22, sharp), edge);   // sharper across clean edges
  vec3 sum = vec3(0.0);
  float wsum = 0.0;
  for (int i = 0; i < 12; i++) {
    vec2 d = o[i] - f;
    float across = dot(d, dir), along = dot(d, vec2(-dir.y, dir.x)) / stretch;
    float w = Kernel(across * across + along * along, lobe);
    sum += c[i] * w;
    wsum += w;
  }
  vec3 r = sum / max(wsum, 1e-4);
  vec3 cmin = min(min(c[3], c[4]), min(c[7], c[8])), cmax = max(max(c[3], c[4]), max(c[7], c[8]));
  return clamp(r, cmin, cmax);
}
#endif

vec3 Sharpen(vec3 c, highp vec2 uv, float strength) {
  // Contrast-adaptive sharpening (after AMD FidelityFX CAS) on the brightness only: the four neighbours are
  // subtracted with a weight that shrinks where the local contrast is already high. The change in brightness is then
  // added to the three channels alike, so colours keep their hue and saturation (sharpening each channel on its own
  // shifted them). Tiny contrasts are left alone: on a video they are mostly the codec's noise and blocks, which
  // sharpening turned into sparkles. Nothing goes past the neighbours' range, so edges get no halo.
  const vec3 kY = vec3(0.299, 0.587, 0.114);
  float yc = dot(c, kY);
  float yn = dot(texture(tex, uv + vec2(0.0, -texel.y)).rgb, kY), ys = dot(texture(tex, uv + vec2(0.0, texel.y)).rgb, kY);
  float yw = dot(texture(tex, uv + vec2(-texel.x, 0.0)).rgb, kY), ye = dot(texture(tex, uv + vec2(texel.x, 0.0)).rgb, kY);
  float mn = min(yc, min(min(yn, ys), min(yw, ye))), mx = max(yc, max(max(yn, ys), max(yw, ye)));
  float amp = sqrt(clamp(min(mn, 1.0 - mx) / max(mx, 1e-4), 0.0, 1.0));
  float k = -amp * (0.2 * sqrt(strength));   // 0.2 at full strength (CAS's maximum), about 0.16 at 65 %
  float over = sharp_over * (mx - mn);
  float y = clamp((yc + k * (yn + ys + yw + ye)) / (1.0 + 4.0 * k), mn - over, mx + over);
  // 2/255 .. 8/255 of local contrast, and none in the darkest areas (below about 10 % brightness), where the codec's
  // blocks and banding are all there is to sharpen.
  float gate = smoothstep(0.008, 0.03, mx - mn) * smoothstep(0.04, 0.12, mx);
  return clamp(c + vec3((y - yc) * gate), 0.0, 1.0);
}

// sRGB-encoded to linear light.
vec3 Linear(vec3 c) { return mix(c / 12.92, pow((c + 0.055) / 1.055, vec3(2.4)), step(0.04045, c)); }

// Saturated mode: gamma 0.9, then the HSV saturation times 1.4, on the encoded colours.
vec3 Saturate(vec3 c) {
  c = pow(max(c, vec3(0.0)), vec3(0.9));
  float mx = max(c.r, max(c.g, c.b)), mn = min(c.r, min(c.g, c.b));
  if (mx <= 0.0) return c;
  float s = min((mx - mn) / mx * saturation, 1.0);   // new saturation
  // Scaling the distance to the maximum keeps hue and value: the minimum lands at mx * (1 - s).
  float d = mx - mn;
  return d > 0.0 ? mx - (mx - c) * (mx * s / d) : c;
}

// Vivid mode: the linear colours through a gamut-stretching matrix (rows sum to 1, so greys stay grey).
const mat3 kVivid = mat3(1.34358, -0.0653, 0.00282,     // columns: what red, green and blue contribute
                         -0.28218, 1.07579, -0.0196,
                         -0.0614, -0.01049, 1.01678);

// How far uv is outside the sharp zone, below 0 inside.
highp float Outside() {
  highp vec2 z = abs(uv - fovea.xy);
  return (oval > 0.5 ? length(z) : max(z.x, z.y)) - warp.x;
}
void main() {
#ifdef UPSCALE
  vec3 c = Upscale();
#else
  vec3 c = texture(tex, at).rgb;
  // Full strength in the middle, none towards the borders: there the lens and the compositor shrink the picture the
  // most, and the detail the sharpening adds turns into sparkling pixels (seen at the top of the view on a PICO 4
  // Pro), where the lens blurs anyway.
  highp vec2 d = abs(uv - 0.5) * 2.0;
  float s = sharp * (1.0 - smoothstep(0.55, 0.85, max(d.x, d.y)));
  if (warp.y > 0.0) {
    // Outside the edge compression's sharp zone one encoded pixel covers several screen pixels: sharpening there only
    // brings out the codec's noise and blocks (and the borders are meant to be soft), so it fades out past the zone.
    s *= 1.0 - smoothstep(0.0, oval > 0.5 ? 0.35 : 0.05, Outside());
  }
#ifdef KEY
  float alpha = KeyAlpha(c);
#endif
  if (s > 0.0) c = Sharpen(c, at, s);
#endif
#ifdef KEY
  // On the soft edge, the key colour's share is taken out: no green fringe.
  c = clamp((c - (1.0 - alpha) * key_rgb) / max(alpha, 0.01), 0.0, 1.0);
#endif
  if (color_mode == 2) c = Saturate(c);
  vec3 l = Linear(c);
  if (color_mode == 1) l = max(kVivid * l, vec3(0.0));
  if (tint > 0.0 && warp.y > 0.0) {
    // The edge compression's sharp zone, a thin outline at its border.
    if (Outside() < 0.0) l = mix(l, vec3(0.0, 0.6, 0.15), tint);
    if (abs(Outside()) < 0.0025) l = vec3(0.0, 1.0, 0.2);
  }
#ifdef DISC
  highp float from = distance(uv, disc.xy);
#endif
#ifdef KEY
#ifdef DISC
  if (from > disc.z) discard;   // a hard rim: blending needs the alpha the key uses
#endif
  color = vec4(l * alpha, alpha);   // premultiplied
#elif defined(DISC)
  color = vec4(l, 1.0 - smoothstep(disc.z, disc.w, from));
#else
  color = vec4(l, 1.0);
#endif
})";

// The program that draws the video, 0 when it does not build.
GLuint LinkVideo(const char* defines) {
  auto compile = [](GLenum type, const char* src) {
    GLuint s = glCreateShader(type);
    glShaderSource(s, 1, &src, nullptr);
    glCompileShader(s);
    GLint ok = 0;
    glGetShaderiv(s, GL_COMPILE_STATUS, &ok);
    if (!ok) {
      char log[1024];
      glGetShaderInfoLog(s, sizeof log, nullptr, log);
      LOGE("shader: %s", log);
    }
    return s;
  };
  const std::string fs = std::string(kFsHeader) + defines + kFsBody;
  GLuint p = glCreateProgram();
  const std::string vs = std::string("#version 300 es\n") + nlp::oval::kSource + kVs;
  glAttachShader(p, compile(GL_VERTEX_SHADER, vs.c_str()));
  glAttachShader(p, compile(GL_FRAGMENT_SHADER, fs.c_str()));
  glLinkProgram(p);
  GLint ok = 0;
  glGetProgramiv(p, GL_LINK_STATUS, &ok);
  return ok ? p : 0u;
}

constexpr int kWarpGrid = 64;   // quads per side when edge compression is undone or a picture moves on (kVs)

struct Swapchain {
  XrSwapchain handle = XR_NULL_HANDLE;
  int width = 0, height = 0;
  std::vector<XrSwapchainImageOpenGLESKHR> images;
  std::vector<GLuint> fbos;
};

struct EyeVideo {
  AImage* image = nullptr;     // picture being shown
  FramePose pose;
  EGLImageKHR egl_image = EGL_NO_IMAGE_KHR;
  GLuint texture = 0;
  float used[2] = {1, 1};      // the picture's share of the decoder's buffer
};

// A picture replaced by a newer one, kept until the GPU has finished the draws that read it: handed back to the
// decoder earlier, it could be overwritten by the next decoded picture while a frame still samples it (tearing).
struct RetiredVideo {
  AImage* image = nullptr;
  EGLImageKHR egl_image = EGL_NO_IMAGE_KHR;
  GLsync fence = nullptr;      // signalled once every GPU command issued before the replacement has run
};

class App {
 public:
  explicit App(android_app* a) : app_(a) {}
  bool Init();
  void Run();
  void Shutdown();

 private:
  bool InitEgl();
  bool InitXr();
  void FillCapabilities();
  void InitActions();
  bool MakeSwapchain(Swapchain& sc, int w, int h);
  bool CreateSwapchains(int w, int h);
  void DestroySwapchains();
  void PollXrEvents();
  void Frame();
  void ApplyPendingConfig();
  void UpdateVideoPair();
  bool UpdateVideo(int eye, uint32_t min_frame, uint32_t keep);
  void CountSlack(int64_t ready_ns);
  bool LeftHand(const nlp::Tracking& t, XrTime time, XrVector3f* at);
  void AddPerformance(const nlp::Stats& s, float secs, float display_ms);
  void ReleaseVideo(int eye);
  void RetireVideo(int eye);     // ReleaseVideo once the GPU is done with the picture
  void ReapRetired(bool wait);   // gives back the retired pictures the GPU is done with (all of them with wait)
  std::vector<RetiredVideo> retired_;
  nlp::Tracking ReadTracking(XrTime target, XrTime display, const XrSpaceLocation& head, const XrSpaceVelocity& head_vel);
  // HTC's runtime gives velocities in another frame than the poses (as ALVR found): on HTC headsets they are worked
  // out from the controller's own poses, frame after frame, instead.
  PoseMotion hand_motion_[2];
  bool htc_ = false;   // an HTC VIVE headset (ro.product.manufacturer)
  // HTC: the head pose sent to the PC, `ahead_ns` after the display time, worked out here from the head's motion over
  // the 10 ms before the display time instead of asked of the runtime for that later time: a VIVE XR Elite showed wide
  // black edges on fast turns. Velocities from the same motion. False: not known.
  bool PredictHead(XrTime display, int64_t ahead_ns, const XrSpaceLocation& head, XrSpaceLocation* out,
                   XrSpaceVelocity* vel);
  void UpdatePrediction(const XrFrameState& fs);
  bool UpdatePanel(nlp::Tracking& t, const XrSpaceLocation& head, bool streaming);
  void ConfigureTracking(uint32_t flags);
  uint32_t HandsAsControllers(XrTime time, const XrPosef& head, nlp::Tracking* t);
  void PlacePanel(const XrPosef& head);
  // The menu's sound settings take effect at once; picture settings are read where the video is drawn.
  void ApplyMenuSettings() {
    audio_out_.volume = menu_settings_.volume;
    mic_muted_ = !menu_settings_.mic;
  }
  // The volume and microphone come from the PC app too (kAudioSettings, applied by Frame) and go back when the menu
  // changes them, so both show the same.
  std::atomic<bool> pc_audio_pending_{false};
  std::atomic<int> pc_audio_volume_{100};
  std::atomic<bool> pc_audio_mic_{true};
  void SendAudioSettings(bool by_user) {
    const nlp::AudioSettings a{uint32_t(menu_settings_.volume), menu_settings_.mic ? 1u : 0u, by_user ? uint32_t(nlp::kAudioByUser) : 0u};
    net_.Send(nlp::kAudioSettings, &a, sizeof a);
  }
  void SaveMenuSettings() {
    ApplyMenuSettings();
    if (!menu_settings_.Save(menu_settings_path_)) LOGE("menu settings: could not save %s", menu_settings_path_.c_str());
    LOGI("menu settings: sharpen %d, colour %d, volume %d%%, microphone %s, local dimming %s", menu_settings_.sharpen,
         menu_settings_.color, menu_settings_.volume, menu_settings_.mic ? "on" : "muted",
         menu_settings_.dimming ? "on" : "off");
  }
  bool UpdateTriggers(const nlp::Tracking& t);   // picks the ray's hand; true: that hand's trigger was just pressed
  // Where the ray of a controller meets a quad (pose, size in metres): u, v from its top-left, and the distance.
  static bool RayHit(const nlp::ControllerState& c, const XrPosef& quad, float w, float h, float* u, float* v,
                     float* dist);
  void SetRay(const nlp::ControllerState& c, float dist);
  // Desktop mode (StreamConfig.mode == kModeDesktop): the PC's screen on a virtual screen, the ray as its mouse.
  bool Desktop() const { return cfg_.mode == nlp::kModeDesktop; }
  void PlaceDesktop(const XrPosef& head);
  void UpdateDesktopPointer(const nlp::Tracking& t, float dt);
  bool UpdateDesktopBar(nlp::Tracking& t);   // true: the ray is on the bar, not on the screen
  bool TestClick(float* u, float* v);
  void DrawDesktop();
  void SendInfoIfChanged(const XrView* views, const XrFrameState& fs);
  void OnMessage(uint8_t type, const uint8_t* data, size_t size);
  void SendStats();
  void ReadControllerBatteries();   // once a second
  struct ControllerBattery { int percent = -1, charging = -1; } controller_battery_[2];   // -1: unknown
  void UpdateAudio();
  // The stream connection (Net): opened when the user picks SteamVR or the desktop on the home screen, so that a
  // running SteamVR does not take the headset over as soon as the app starts; closed again when the desktop is left.
  void StartStream();
  void StopStream();
  void StopAudio();   // PC sound and microphone off now (UpdateAudio only runs every 250 ms)
  bool stream_on_ = false, desktop_asked_ = false;
  int64_t opened_ns_ = NowNs();   // this view, or its last return to the home
  bool stream_paused_ = false;   // closed because the app left VR: opened again when the session runs

  android_app* app_;
  // EGL / GL
  EGLDisplay display_ = EGL_NO_DISPLAY;
  EGLConfig egl_config_ = nullptr;
  EGLContext context_ = EGL_NO_CONTEXT;
  EGLSurface surface_ = EGL_NO_SURFACE;
  PFNEGLGETNATIVECLIENTBUFFERANDROIDPROC eglGetNativeClientBufferANDROID_ = nullptr;
  PFNEGLCREATEIMAGEKHRPROC eglCreateImageKHR_ = nullptr;
  PFNEGLDESTROYIMAGEKHRPROC eglDestroyImageKHR_ = nullptr;
  PFNGLEGLIMAGETARGETTEXTURE2DOESPROC glEGLImageTargetTexture2DOES_ = nullptr;
  GLuint program_ = 0, disc_program_ = 0 /* the foveated encoder's disc */, upscale_program_ = 0, vao_ = 0;
  GLuint key_program_ = 0, key_disc_program_ = 0;   // the chroma key's, built when it is first switched on
  bool key_program_tried_ = false;
  // OpenXR
  XrInstance instance_ = XR_NULL_HANDLE;
  XrSystemId system_ = XR_NULL_SYSTEM_ID;
  XrSession session_ = XR_NULL_HANDLE;
  XrSpace base_space_ = XR_NULL_HANDLE, view_space_ = XR_NULL_HANDLE;
  XrSessionState state_ = XR_SESSION_STATE_UNKNOWN;
  bool session_running_ = false, quit_ = false;
  nlv::XrSupport xr_;              // vendor extensions the runtime offers (xr_vendor.h)
  nlc::Capabilities caps_{};       // sent to the PC app over the control channel (nl_control.h)
  uint32_t layer_fx_ = 2;          // 0 none, 1 normal, 2 quality super-sampling and sharpening of the video
  int64_t layer_fx_read_ns_ = 0;
  // Our own sharpening, percent: the PC's (StreamConfig.sharpen), else 50; `setprop debug.newlink.sharpen 0..100`
  // overrides it.
  uint32_t sharpen_ = 100;
  // The strength drawn, eased towards sharpen_ over about a third of a second: a new menu choice fades in instead of
  // jumping, so the codec's noise does not flare up at once.
  float sharp_shown_ = 1.0f;
  uint32_t pc_sharpen_ = 100;        // what the PC asks for (StreamConfig.sharpen), shown as "Auto" in the menu
  bool sharpen_by_runtime_ = false;  // PICO's super resolution runs on the video: our shader does not sharpen
  // The SteamVR menu's settings (menu_settings.h), loaded at start and saved when the menu changes one.
  MenuSettings menu_settings_;
  std::string menu_settings_path_;
  std::atomic<bool> mic_muted_{false};
  uint32_t keep_frames_ = 1;       // pictures allowed to wait (jitter buffer), `setprop debug.newlink.keep 0..3`
  // Pose prediction: the tracking sent to the PC is predicted for the time its picture will be on screen, the
  // display time plus the measured pipeline latency (`setprop debug.newlink.predict 0..150`, % of that latency).
  uint32_t predict_pct_ = 100;
  // `setprop debug.newlink.upscale 1`: edge-adaptive upscaling instead of plain bilinear. Off by default: the first
  // version took 53 ms of GPU per frame at 2208 px (twelve samples of the YUV picture per pixel) and dropped to 18 fps.
  bool upscale_on_ = false;
  // PICO's compositor super resolution (XR_PICO_layer_settings, the one PICO Connect uses): when the PC sends a picture
  // smaller than its render (StreamConfig.output_size), the swapchain keeps the decoded size and the compositor
  // upscales it with Snapdragon Game Super Resolution on the way to the display. The PC app's video tab chooses
  // (StreamConfig.super_resolution), `setprop debug.newlink.sr 0|1|2` overrides it: off, GSR, NGSR (PICO's neural
  // variant, default). NGSR drew text about 40 % sharper than GSR at the same 1472 px
  // (VRChat, 2026-12-03), steady in still and moving views, and cost the compositor less (2.5 ms against 3.7).
  uint32_t pico_sr_ = 2;
  bool PicoSuperResolution() const { return xr_.pico_layer_settings && pico_sr_ != 0; }
  // Whether the video layer gets PICO's super resolution: any picture shown at its decoded size, smaller than the PC's
  // render or not, and edge compression once our shader has expanded it to the full output_size, as PICO Connect
  // does (1472 px decoded into 2208 px eye buffers). On a full-size 2208 px picture it still redraws edges and
  // textures: the compositor's GPU time rose from 1.6 to 3.9 ms (NGSR) and fine detail about 2.5 times (VRChat,
  // 2026-12-03). On edge compression at 1472 px it came closest to PICO Connect's 1472 px of every variant compared
  // (VRChat, 2026-12-05). The runtime drops it silently when the app's own GPU frame grows (our shader's sharpening
  // took it from 5 to 6.6 ms): the PC sharpens instead (kInfoSharpenOnPc). `setprop debug.newlink.sr_up 0` (read at
  // stream start) leaves the expanded picture without it, for comparisons.
  bool sr_expanded_ = true;
  bool PicoSrOnVideo() const {
    if (!PicoSuperResolution()) return false;
    if (fovea_.on()) return sr_expanded_;
    if (warp_.on) return sr_expanded_ && swapchains_[0].width > int(cfg_.width);
    return swapchains_[0].width == int(cfg_.width);
  }
  // Meta's compositor sharpens the video itself (XR_FB_composition_layer_settings, layer_fx_; its "quality" mode is
  // Meta Quest Super Resolution). Our shader would sharpen the same picture a second time and add to the app's GPU
  // frame, so the PC sharpens before encoding instead, as under PICO's super resolution.
  bool MetaFilterOnVideo() const { return xr_.fb_layer_settings && layer_fx_ != 0; }
  bool RuntimeSharpens() const { return PicoSuperResolution() || MetaFilterOnVideo(); }
  // Edge compression of the current stream (StreamConfig.warp_*): the shader undoes it into an output_size swapchain.
  nlp::EdgeWarp warp_;
  nlp::Fovea fovea_;   // the foveated encoder's picture (StreamConfig.fovea_*), in place of it; off without one
  int64_t latency_ns_ = 0;         // measured: display time of a picture minus the time its pose was sampled
  int64_t horizon_ns_ = 0;         // how far ahead of the display time the sent pose is
  uint32_t last_shown_frame_ = 0;
  // Per second: largest difference between the pose a shown picture was rendered for and the head pose when it is
  // on screen (what the runtime has to reproject), and the largest jump of the head between two display frames.
  float miss_mm_ = 0, miss_deg_ = 0, head_turn_deg_ = 0;
  XrQuaternionf last_head_q_{0, 0, 0, 1};
  uint32_t empty_ = 0;
  // Display frames where one eye's next picture was decoded and the other's not yet: both keep the previous one,
  // since two eyes showing different moments look torn as soon as the picture moves (turning with the stick).
  uint32_t eye_wait_ = 0;
  bool pair_eyes_ = true;
  std::vector<uint32_t> queued_[2], both_;   // UpdateVideoPair's lists, kept to avoid allocating every frame
  std::atomic<uint32_t> key_asked_{0};
  uint32_t head_untracked_ = 0, head_rot_untracked_ = 0;
  float head_jump_mm_ = 0;
  XrVector3f last_head_{};
  bool have_last_head_ = false;
  PFN_xrRequestDisplayRefreshRateFB xrRequestDisplayRefreshRateFB_ = nullptr;
  PFN_xrGetDisplayRefreshRateFB xrGetDisplayRefreshRateFB_ = nullptr;
  // Space warp: the PC sends every other picture, the headset makes the ones between (kSpaceWarp, space_warp.h).
  SpaceWarp space_warp_;
  std::atomic<bool> space_warp_asked_{false};
  bool SpaceWarpOn() const {
    return space_warp_asked_ && video_ready_ && cfg_.mode == nlp::kModeVr && space_warp_.usable();
  }
  uint32_t warp_shown_[2] = {};   // frame number of the picture each eye last gave to space_warp_
  int warp_again_[2] = {};        // times it was shown again since
  uint32_t warp_frames_ = 0, warp_repeats_ = 0, loops_ = 0;   // statistics, per second
  void SetColorSpace();
  int64_t swapchain_format_ = 0;
  uint32_t rec_width_ = 1920, rec_height_ = 1920;
  Swapchain swapchains_[2];
  // Controllers
  XrActionSet action_set_ = XR_NULL_HANDLE;
  XrPath hand_path_[2] = {};
  XrAction a_grip_pose_ = XR_NULL_HANDLE, a_aim_pose_ = XR_NULL_HANDLE, a_trigger_ = XR_NULL_HANDLE,
           a_squeeze_ = XR_NULL_HANDLE, a_stick_ = XR_NULL_HANDLE, a_stick_click_ = XR_NULL_HANDLE,
           a_stick_touch_ = XR_NULL_HANDLE, a_trigger_touch_ = XR_NULL_HANDLE, a_btn_a_touch_ = XR_NULL_HANDLE,
           a_btn_b_touch_ = XR_NULL_HANDLE, a_thumbrest_touch_ = XR_NULL_HANDLE, a_btn_a_ = XR_NULL_HANDLE,
           a_btn_b_ = XR_NULL_HANDLE, a_menu_ = XR_NULL_HANDLE, a_haptic_ = XR_NULL_HANDLE,
           a_battery_ = XR_NULL_HANDLE;   // PICO
  XrSpace grip_space_[2] = {}, aim_space_[2] = {};
  // Eye gaze (XR_EXT_eye_gaze_interaction), for the foveated encoding: read and sent while the PC asks (kTrackGaze). In
  // an action set of its own, on headsets where nothing else gives the gaze: the controllers' set stays as it is.
  bool has_eye_gaze_ = false;
  XrActionSet gaze_set_ = XR_NULL_HANDLE;
  XrAction a_gaze_ = XR_NULL_HANDLE;
  XrSpace gaze_space_ = XR_NULL_HANDLE;
  int gaze_log_state_ = -100;
  uint32_t gaze_log_n_ = 0;
  uint32_t fovea_tint_ = 0;   // test tint of the sharp zone, percent (debug.newlink.fovea_tint)
  uint32_t gaze_gain_ = 100;     // percent on the eye-look angles (debug.newlink.gaze_gain)
  bool look_init_ = false;
  float look_x_ = 0, look_y_ = 0;   // smoothed eye-look yaw and pitch, radians
  void SendGaze(XrTime time);
  // Development test, without a PC: `setprop debug.newlink.tracking <TrackingFlags>` runs the face, eye and hand
  // trackers as a stream would ask, and logs what they give once per second. 0 or unset: off.
  void TestTracking(XrTime time);
  int64_t test_tracking_read_ns_ = 0, test_tracking_log_ns_ = 0;
  uint32_t test_tracking_ = 0;
  // Stream
  Net net_;
  std::string device_name_;
  std::mutex cfg_mu_;
  bool cfg_pending_ = false;
  nlp::StreamConfig cfg_{}, pending_cfg_{};
  std::atomic<bool> video_ready_{false};
  std::mutex dec_mu_;            // held by the network thread while it feeds the decoders
  Decoder decoders_[2];
  EyeVideo video_[2];
  std::mutex haptic_mu_;
  std::vector<nlp::Haptics> haptics_;
  nlp::HeadsetInfo sent_info_{};
  bool info_sent_ = false;
  std::atomic<bool> resend_info_{false};
  float refresh_hz_ = 72;
  // Audio
  JNIEnv* env_ = nullptr;
  std::mutex audio_mu_;
  AudioOut audio_out_;
  Microphone mic_;
  std::atomic<uint32_t> want_audio_{0};   // nlp::AudioFlags asked by the PC (0 when disconnected)
  uint32_t audio_state_ = 0;              // flags currently applied
  bool mic_permission_asked_ = false;
  uint32_t mic_seq_ = 0;
  int64_t last_audio_check_ns_ = 0;
  // Panel (PC list, home screen, menu over the game) and its surroundings
  Control& control_ = SharedControl();   // the process's control channel, shared with the window
  DeviceTelemetry device_;        // battery, thermal state, Wi-Fi (telemetry.h), sent with the stream statistics
  nlw::WifiLock wifi_lock_;       // low-latency Wi-Fi while a PC is connected (wifi_lock.h)
  float display_hz_ = 0;
  Panel panel_;
  Scene scene_;
  bool body_permission_asked_ = false;   // kMetaBodyPermission, for the body and the hands' wide motion: asked once
  bool remake_hands_ = false;            // once its dialog is closed
  Capsense capsense_;
  std::atomic<uint32_t> finger_range_{nlp::kFingersNatural};   // kFingerRange
  Passthrough passthrough_;   // the real room behind the panel (menu_settings_.passthrough)
  BodyFace body_face_;   // face and body tracking for the PC (StreamConfig.tracking)
  std::atomic<int64_t> tracking_request_{-1};   // kTrackingRequest not applied yet (-1: none)
  bool panel_ok_ = false, panel_shown_ = false, menu_open_ = false;
  bool recenter_flip_ = false;   // nlp::kHeadRecenter, flipped by the menu's Recenter button
  bool library_settings_ = false;   // the Library's settings screen is open
  int library_page_ = 0;
  Swapchain panel_sc_;
  XrPosef panel_pose_{{0, 0, 0, 1}, {0, 1.5f, -2}};
  XrPosef grid_inv_{{0, 0, 0, 1}, {0, 0, 0}};   // base space -> floor grid anchored under the user (PlacePanel)
  int ray_hand_ = 1;              // hand whose ray points at the panel (the last one that pressed its trigger)
  bool ray_hit_ = false;
  XrVector3f ray_from_{}, ray_to_{};
  bool trigger_down_[2] = {};
  bool menu_was_ = false, menu_consumed_ = false;
  int64_t menu_down_ns_ = 0, menu_forward_until_ns_ = 0;
  float stat_mbps_ = 0, stat_decode_ms_ = 0;
  perf::History performance_;     // the overlay's (performance.h); empty while no stream runs
  std::mutex pc_performance_mu_;
  nlp::Performance pc_performance_{};
  int64_t pc_performance_ns_ = 0;   // when it came, 0: never
  std::atomic<int64_t> receive_ns_{0};   // spent receiving both eyes' pictures, since the last statistics
  double display_sum_ms_ = 0;       // from a picture being ready to its display, slack_n_ of them
  XrTime display_time_ = 0;         // of the frame being made
  // Desktop mode
  Swapchain desktop_sc_;
  XrPosef desktop_pose_{{0, 0, 0, 1}, {0, 1.5f, -2}};
  bool desktop_placed_ = false, bar_shown_ = false;
  XrTime recentre_at_ = 0;   // the headset was recentred: the panel and the screen come back in front then; 0 no
  XrPosef bar_pose_{{0, 0, 0, 1}, {0, 1, -2}};   // the bar under the virtual screen (UpdateDesktopBar)
  float BarHigh() const { return Panel::kMetersHigh * float(panel_.DesktopStrip()) / Panel::kHeight; }
  XrExtent2Df DesktopSize() const {
    XrExtent2Df s;
    DesktopMeters(menu_settings_.desktop_size, desktop_sc_.width, desktop_sc_.height, &s.width, &s.height);
    return s;
  }
  std::mutex desktop_mu_;
  nlp::DesktopInfo desktop_info_{};
  nlp::Pointer pointer_sent_{-1, -1, 0, 0, 0};
  float wheel_acc_ = 0, hwheel_acc_ = 0;
  bool left_held_back_ = false;   // a trigger press that only moved the ray to this hand: no click until released
  int64_t last_frame_ns_ = 0;
  Swapchain ray_sc_[2];           // the ray and the controllers over the panel or screen, transparent elsewhere
  XrPosef ray_eye_[2] = {};
  GLuint ray_depth_[2] = {};       // depth of the controller models in ray_sc_
  XrFovf ray_fov_[2] = {};
  // Statistics
  std::atomic<uint32_t> frames_received_{0};
  uint32_t frames_shown_ = 0, last_decoded_ = 0, last_decoded_left_ = 0;
  double slack_sum_ = 0, slack_min_ = 1e9;
  int64_t eye_in_gap_ns_ = 0, eye_out_gap_ns_ = 0, pick_ns_ = 0;   // sums over the last second (SendStats)
  uint32_t eye_gaps_ = 0, picks_ = 0;
  std::vector<float> slacks_;
  int slack_n_ = 0;
  uint64_t last_decode_ns_ = 0, last_bytes_ = 0;
  int64_t last_stats_ns_ = 0;
  int64_t last_key_request_ns_ = 0;   // network thread
  // A decoder that refuses every picture (seen when PICO's settings open over the stream: one eye's decoder stops
  // for good and the picture freezes) is restarted, with the other one, by the render thread.
  uint32_t refused_in_a_row_[2] = {0, 0};   // network thread
  std::atomic<bool> restart_decoders_{false};
};

bool App::InitEgl() {
  display_ = eglGetDisplay(EGL_DEFAULT_DISPLAY);
  if (!eglInitialize(display_, nullptr, nullptr)) return false;
  const EGLint attribs[] = {EGL_RED_SIZE, 8, EGL_GREEN_SIZE, 8, EGL_BLUE_SIZE, 8, EGL_ALPHA_SIZE, 8,
                            EGL_RENDERABLE_TYPE, EGL_OPENGL_ES3_BIT_KHR, EGL_SURFACE_TYPE, EGL_PBUFFER_BIT, EGL_NONE};
  EGLint n = 0;
  if (!eglChooseConfig(display_, attribs, &egl_config_, 1, &n) || n < 1) return false;
  const EGLint ctx_attribs[] = {EGL_CONTEXT_CLIENT_VERSION, 3, EGL_NONE};
  context_ = eglCreateContext(display_, egl_config_, EGL_NO_CONTEXT, ctx_attribs);
  const EGLint pb[] = {EGL_WIDTH, 16, EGL_HEIGHT, 16, EGL_NONE};
  surface_ = eglCreatePbufferSurface(display_, egl_config_, pb);
  if (context_ == EGL_NO_CONTEXT || !eglMakeCurrent(display_, surface_, surface_, context_)) return false;
  eglGetNativeClientBufferANDROID_ =
      reinterpret_cast<PFNEGLGETNATIVECLIENTBUFFERANDROIDPROC>(eglGetProcAddress("eglGetNativeClientBufferANDROID"));
  eglCreateImageKHR_ = reinterpret_cast<PFNEGLCREATEIMAGEKHRPROC>(eglGetProcAddress("eglCreateImageKHR"));
  eglDestroyImageKHR_ = reinterpret_cast<PFNEGLDESTROYIMAGEKHRPROC>(eglGetProcAddress("eglDestroyImageKHR"));
  glEGLImageTargetTexture2DOES_ =
      reinterpret_cast<PFNGLEGLIMAGETARGETTEXTURE2DOESPROC>(eglGetProcAddress("glEGLImageTargetTexture2DOES"));
  if (!eglGetNativeClientBufferANDROID_ || !eglCreateImageKHR_ || !glEGLImageTargetTexture2DOES_) return false;

  program_ = LinkVideo("");
  disc_program_ = LinkVideo("#define DISC 1\n");
  upscale_program_ = LinkVideo("#define UPSCALE 1\n");
  if (!program_) return false;
  if (!upscale_program_) LOGE("upscaling shader failed: pictures are shown with plain filtering");
  glGenVertexArrays(1, &vao_);
  for (auto& v : video_) glGenTextures(1, &v.texture);
  return true;
}

// The rest of the capabilities, once the session exists (refresh rates need it). The runtime and extension parts were
// filled while the instance was created.
void App::FillCapabilities() {
  caps_.version = 1;
  caps_.app_version_code = kAppVersionCode;
  std::snprintf(caps_.app_version, sizeof caps_.app_version, "%s", kAppVersionName);
  char prop[PROP_VALUE_MAX] = {};
  __system_property_get("ro.product.manufacturer", prop);
  std::snprintf(caps_.manufacturer, sizeof caps_.manufacturer, "%s", prop);
  htc_ = !strcasecmp(prop, "HTC");
  prop[0] = 0;
  __system_property_get("ro.product.model", prop);
  std::snprintf(caps_.model, sizeof caps_.model, "%s", prop);
  caps_.recommended_width = rec_width_;
  caps_.recommended_height = rec_height_;
  caps_.codecs = kDecoderCodecs;
  PFN_xrEnumerateDisplayRefreshRatesFB rates = nullptr;
  if (xr_.refresh_rate)
    xrGetInstanceProcAddr(instance_, "xrEnumerateDisplayRefreshRatesFB", reinterpret_cast<PFN_xrVoidFunction*>(&rates));
  uint32_t n = 0;
  if (rates && XR_SUCCEEDED(rates(session_, 0, &n, nullptr)) && n) {
    std::vector<float> r(n);
    if (XR_SUCCEEDED(rates(session_, n, &n, r.data()))) {
      r.resize(n);
      // 200 and 207 Hz are unstable on Quest 3: never offered. Of what is left, the highest ones that fit.
      r.erase(std::remove_if(r.begin(), r.end(), [](float hz) { return hz > nlc::kMaxRefreshHz + 0.5f; }), r.end());
      std::sort(r.begin(), r.end());
      const size_t room = std::size(caps_.refresh_rates), first = r.size() > room ? r.size() - room : 0;
      caps_.refresh_count = uint32_t(r.size() - first);
      for (size_t i = first; i < r.size(); i++) caps_.refresh_rates[i - first] = r[i];
    }
  }
  LOGI("capabilities: %s %s, runtime %s, system %s, features 0x%llx, %u refresh rates", caps_.manufacturer, caps_.model,
       caps_.runtime, caps_.system, static_cast<unsigned long long>(caps_.features), caps_.refresh_count);
}

// The PC encodes BT.709 (sRGB primaries). Runtimes with XR_FB_color_space are told so, and convert to their panel:
// without it, a wide-gamut panel such as the Quest Pro's may show the picture with stretched, over-saturated
// colours. The colour modes (natural, vivid, saturated) then look the same on every headset.
// `setprop debug.newlink.colorspace <n>` picks another one (XrColorSpaceFB: 0 unmanaged, 1 Rec.2020, 2 Rec.709,
// 3 Rift CV1, 4 Rift S, 5 Quest, 6 P3, 7 Adobe RGB) to compare.
void App::SetColorSpace() {
  if (!xr_.color_space) return;
  XrSystemColorSpacePropertiesFB native{XR_TYPE_SYSTEM_COLOR_SPACE_PROPERTIES_FB};
  XrSystemProperties sp{XR_TYPE_SYSTEM_PROPERTIES, &native};
  xrGetSystemProperties(instance_, system_, &sp);
  PFN_xrEnumerateColorSpacesFB enumerate = nullptr;
  PFN_xrSetColorSpaceFB set = nullptr;
  xrGetInstanceProcAddr(instance_, "xrEnumerateColorSpacesFB", reinterpret_cast<PFN_xrVoidFunction*>(&enumerate));
  xrGetInstanceProcAddr(instance_, "xrSetColorSpaceFB", reinterpret_cast<PFN_xrVoidFunction*>(&set));
  if (!enumerate || !set) return;
  uint32_t n = 0;
  std::vector<XrColorSpaceFB> spaces;
  if (XR_SUCCEEDED(enumerate(session_, 0, &n, nullptr)) && n) {
    spaces.resize(n);
    if (XR_FAILED(enumerate(session_, n, &n, spaces.data()))) spaces.clear();
  }
  XrColorSpaceFB want = XR_COLOR_SPACE_REC709_FB;
  char p[PROP_VALUE_MAX];
  if (__system_property_get("debug.newlink.colorspace", p) > 0) want = static_cast<XrColorSpaceFB>(std::atoi(p));
  bool listed = false;
  for (auto s : spaces) listed = listed || s == want;
  const XrResult r = listed ? set(session_, want) : XR_ERROR_VALIDATION_FAILURE;
  LOGI("colour space: panel %d, %u offered, using %d (%s)", int(native.colorSpace), n, int(want),
       XR_SUCCEEDED(r) ? "set" : listed ? "refused" : "not offered");
}

bool App::InitXr() {
  PFN_xrInitializeLoaderKHR init_loader = nullptr;
  xrGetInstanceProcAddr(XR_NULL_HANDLE, "xrInitializeLoaderKHR", reinterpret_cast<PFN_xrVoidFunction*>(&init_loader));
  if (!init_loader) return false;
  XrLoaderInitInfoAndroidKHR li{XR_TYPE_LOADER_INIT_INFO_ANDROID_KHR};
  li.applicationVM = app_->activity->vm;
  li.applicationContext = app_->activity->clazz;
  if (!XrOk(init_loader(reinterpret_cast<XrLoaderInitInfoBaseHeaderKHR*>(&li)), "xrInitializeLoaderKHR")) return false;
  LOGI("PICO API class: %s", nlv::MarkPicoApiClass(li) ? "marked" : "not available");

  uint32_t n = 0;
  xrEnumerateInstanceExtensionProperties(nullptr, 0, &n, nullptr);
  std::vector<XrExtensionProperties> exts(n, {XR_TYPE_EXTENSION_PROPERTIES});
  xrEnumerateInstanceExtensionProperties(nullptr, n, &n, exts.data());
  std::vector<const char*> enable = {XR_KHR_ANDROID_CREATE_INSTANCE_EXTENSION_NAME, XR_KHR_OPENGL_ES_ENABLE_EXTENSION_NAME};
  std::string list;
  for (auto& e : exts) list += std::string(e.extensionName) + " ";
  xr_ = nlv::PickExtensions(exts, &enable);
  // What this app does with the stream, whatever the runtime.
  caps_.features = xr_.features | kAppFeatures | (xr_.pico_layer_settings ? nlc::kFeatSuperResolution : 0);
  body_face_.PickExtensions(exts, &enable);
  // Quest's runtime only: it names its Touch controllers. The others keep the fingers the PC guesses from the buttons.
  const bool capsense = (xr_.touch_plus || xr_.touch_pro) && capsense_.PickExtensions(exts, &enable);
  for (auto& e : exts)
    if (!std::strcmp(e.extensionName, XR_EXT_EYE_GAZE_INTERACTION_EXTENSION_NAME)) {
      bool added = false;
      for (const char* n : enable) added = added || !std::strcmp(n, XR_EXT_EYE_GAZE_INTERACTION_EXTENSION_NAME);
      if (!added) enable.push_back(XR_EXT_EYE_GAZE_INTERACTION_EXTENSION_NAME);
      has_eye_gaze_ = true;   // confirmed below, from the system's properties
    }
  const size_t without_passthrough = enable.size();
  passthrough_.PickExtensions(exts, &enable);
  // Logged in pieces: Android cuts log lines at about 4 KB, and the list is longer.
  for (size_t i = 0; i < list.size(); i += 900) LOGI("OpenXR extensions: %s", list.substr(i, 900).c_str());
  LOGI("PICO layer settings (super resolution): %s", xr_.pico_layer_settings ? "yes" : "no");

  XrInstanceCreateInfoAndroidKHR android_info{XR_TYPE_INSTANCE_CREATE_INFO_ANDROID_KHR};
  android_info.applicationVM = app_->activity->vm;
  android_info.applicationActivity = app_->activity->clazz;
  XrInstanceCreateInfo ci{XR_TYPE_INSTANCE_CREATE_INFO};
  ci.next = &android_info;
  std::strcpy(ci.applicationInfo.applicationName, "NewLink");
  ci.applicationInfo.applicationVersion = 1;
  std::strcpy(ci.applicationInfo.engineName, "NewLink");
  ci.applicationInfo.apiVersion = XR_MAKE_VERSION(1, 0, 34);
  ci.enabledExtensionCount = uint32_t(enable.size());
  ci.enabledExtensionNames = enable.data();
  // Quest 3 lists 96, 100 and more than 120 Hz only to apps that declare patch 63 or later (Meta's display refresh rate
  // documentation). Elsewhere, and if refused, the version NewLink has always declared.
  char maker[PROP_VALUE_MAX] = {};
  __system_property_get("ro.product.manufacturer", maker);
  if (!strcasecmp(maker, "Oculus") || !strcasecmp(maker, "Meta")) {
    ci.applicationInfo.apiVersion = XR_MAKE_VERSION(1, 0, 63);
    const XrResult r = xrCreateInstance(&ci, &instance_);
    if (XR_FAILED(r)) {
      LOGE("xrCreateInstance as OpenXR 1.0.63: %d, trying 1.0.34", int(r));
      instance_ = XR_NULL_HANDLE;
      ci.applicationInfo.apiVersion = XR_MAKE_VERSION(1, 0, 34);
    }
  }
  if (!instance_ && !XrOk(xrCreateInstance(&ci, &instance_), "xrCreateInstance")) {
    // Not worth losing the app for: once more without the passthrough's extensions.
    if (enable.size() == without_passthrough) return false;
    passthrough_ = {};
    ci.enabledExtensionCount = uint32_t(without_passthrough);
    if (!XrOk(xrCreateInstance(&ci, &instance_), "xrCreateInstance, without passthrough")) return false;
  }
  XrInstanceProperties ip{XR_TYPE_INSTANCE_PROPERTIES};
  xrGetInstanceProperties(instance_, &ip);
  LOGI("runtime: %s %u.%u.%u", ip.runtimeName, XR_VERSION_MAJOR(ip.runtimeVersion), XR_VERSION_MINOR(ip.runtimeVersion),
       XR_VERSION_PATCH(ip.runtimeVersion));
  std::snprintf(caps_.runtime, sizeof caps_.runtime, "%s", ip.runtimeName);
  caps_.runtime_major = uint16_t(XR_VERSION_MAJOR(ip.runtimeVersion));
  caps_.runtime_minor = uint16_t(XR_VERSION_MINOR(ip.runtimeVersion));
  caps_.runtime_patch = uint32_t(XR_VERSION_PATCH(ip.runtimeVersion));

  XrSystemGetInfo sg{XR_TYPE_SYSTEM_GET_INFO};
  sg.formFactor = XR_FORM_FACTOR_HEAD_MOUNTED_DISPLAY;
  if (!XrOk(xrGetSystem(instance_, &sg, &system_), "xrGetSystem")) return false;
  XrSystemEyeGazeInteractionPropertiesEXT gaze_props{XR_TYPE_SYSTEM_EYE_GAZE_INTERACTION_PROPERTIES_EXT};
  XrSystemSpaceWarpPropertiesFB warp_props{XR_TYPE_SYSTEM_SPACE_WARP_PROPERTIES_FB};
  if (xr_.space_warp) gaze_props.next = &warp_props;
  XrSystemProperties sp{XR_TYPE_SYSTEM_PROPERTIES, has_eye_gaze_ ? static_cast<void*>(&gaze_props) : gaze_props.next};
  if (XR_SUCCEEDED(xrGetSystemProperties(instance_, system_, &sp))) {
    std::snprintf(caps_.system, sizeof caps_.system, "%s", sp.systemName);
    caps_.vendor_id = sp.vendorId;
  }
  has_eye_gaze_ = has_eye_gaze_ && gaze_props.supportsEyeGazeInteraction;
  if (!has_eye_gaze_) caps_.features &= ~nlc::kFeatEyeGaze;   // listed by headsets without eye tracking too
  LOGI("eye gaze: %s", has_eye_gaze_ ? "yes" : "no");
  PFN_xrGetOpenGLESGraphicsRequirementsKHR gles_req = nullptr;
  xrGetInstanceProcAddr(instance_, "xrGetOpenGLESGraphicsRequirementsKHR", reinterpret_cast<PFN_xrVoidFunction*>(&gles_req));
  XrGraphicsRequirementsOpenGLESKHR req{XR_TYPE_GRAPHICS_REQUIREMENTS_OPENGL_ES_KHR};
  if (!gles_req || !XrOk(gles_req(instance_, system_, &req), "xrGetOpenGLESGraphicsRequirementsKHR")) return false;
  if (xr_.refresh_rate) {
    xrGetInstanceProcAddr(instance_, "xrRequestDisplayRefreshRateFB",
                          reinterpret_cast<PFN_xrVoidFunction*>(&xrRequestDisplayRefreshRateFB_));
    xrGetInstanceProcAddr(instance_, "xrGetDisplayRefreshRateFB",
                          reinterpret_cast<PFN_xrVoidFunction*>(&xrGetDisplayRefreshRateFB_));
  }

  uint32_t vn = 0;
  xrEnumerateViewConfigurationViews(instance_, system_, XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO, 0, &vn, nullptr);
  std::vector<XrViewConfigurationView> vcv(vn, {XR_TYPE_VIEW_CONFIGURATION_VIEW});
  xrEnumerateViewConfigurationViews(instance_, system_, XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO, vn, &vn, vcv.data());
  if (vn >= 1) {
    rec_width_ = vcv[0].recommendedImageRectWidth;
    rec_height_ = vcv[0].recommendedImageRectHeight;
  }
  LOGI("recommended size per eye %ux%u", rec_width_, rec_height_);

  if (!InitEgl()) {
    LOGE("EGL / GL setup failed");
    return false;
  }
  if (xr_.space_warp) {
    space_warp_.SetSize(warp_props.recommendedMotionVectorImageRectWidth, warp_props.recommendedMotionVectorImageRectHeight);
  }
  {
    // PICO, Android XR and Quest 1 runtimes list XR_FB_space_warp too, but a PICO 4 Pro took the frames and showed a broken
    // picture. Only Quest 2 and later name the Touch Plus controllers. Test switch, read here:
    // `setprop debug.newlink.warp runtime|own`.
    char p[PROP_VALUE_MAX] = {};
    __system_property_get("debug.newlink.warp", p);
    const bool can = xr_.space_warp && xrGetDisplayRefreshRateFB_;
    const bool runtime = can && std::strcmp(p, "own") && (xr_.touch_plus || !std::strcmp(p, "runtime"));
    space_warp_.SetOwn(!runtime);
    const bool motion = space_warp_.FindMotionEstimation();
    LOGI("space warp: %s, vectors %ux%u, motion estimation %s", runtime ? "by the runtime" : "by NewLink",
         warp_props.recommendedMotionVectorImageRectWidth, warp_props.recommendedMotionVectorImageRectHeight,
         motion ? "yes" : "no");
  }
  if (space_warp_.usable()) caps_.features |= nlc::kFeatSpaceWarp;
  XrGraphicsBindingOpenGLESAndroidKHR gb{XR_TYPE_GRAPHICS_BINDING_OPENGL_ES_ANDROID_KHR};
  gb.display = display_;
  gb.config = egl_config_;
  gb.context = context_;
  XrSessionCreateInfo sci{XR_TYPE_SESSION_CREATE_INFO};
  sci.next = &gb;
  sci.systemId = system_;
  if (!XrOk(xrCreateSession(instance_, &sci, &session_), "xrCreateSession")) return false;
  SetColorSpace();
  passthrough_.Init(instance_, system_, session_);
  if (passthrough_.available()) caps_.features |= nlc::kFeatPassthrough;
  body_face_.Init(instance_, session_, nlv::PicoRuntimeGetProcAddr());
  if (body_face_.body_available()) caps_.features |= nlc::kFeatBodyTrackingBd;
  if (body_face_.meta_body_available()) caps_.features |= nlc::kFeatBodyTrackingMeta;
  if (body_face_.meta_body_inside_out()) caps_.features |= nlc::kFeatBodyTrackingInsideOut;
  if (body_face_.pico_face_available()) caps_.features |= nlc::kFeatFaceTrackingPico;
  if (!body_face_.fb_face_available()) caps_.features &= ~nlc::kFeatFaceTrackingFb;   // listed but not usable
  if (body_face_.fb_eyes_available() || body_face_.pico_face_available()) caps_.features |= nlc::kFeatEyeGaze;
  // HTC: the face needs HTC's face or eye tracker plugged in; its eye weights also give the foveated encoder a gaze.
  if (!body_face_.htc_face_available()) caps_.features &= ~nlc::kFeatFaceTrackingHtc;   // listed but no tracker
  if (body_face_.htc_eye_available()) caps_.features |= nlc::kFeatEyeGaze;
  if (!body_face_.hands_available()) caps_.features &= ~nlc::kFeatHandTracking;   // listed but not usable
  ConfigureTracking(0);
  if (body_face_.fast_hands_available()) caps_.features |= nlc::kFeatFastMotion;
  if (body_face_.wide_hands_available()) caps_.features |= nlc::kFeatWideMotion;
  if (capsense) body_face_.CameraHandsOnly();
  if (capsense && body_face_.hands_available()) capsense_.Init(instance_, session_);
  if (capsense_.available()) caps_.features |= nlc::kFeatCapsense;
  FillCapabilities();

  uint32_t sn = 0;
  xrEnumerateReferenceSpaces(session_, 0, &sn, nullptr);
  std::vector<XrReferenceSpaceType> spaces(sn);
  xrEnumerateReferenceSpaces(session_, sn, &sn, spaces.data());
  XrReferenceSpaceCreateInfo rs{XR_TYPE_REFERENCE_SPACE_CREATE_INFO};
  rs.poseInReferenceSpace.orientation.w = 1;
  rs.referenceSpaceType = XR_REFERENCE_SPACE_TYPE_LOCAL;
  for (auto s : spaces)
    if (s == XR_REFERENCE_SPACE_TYPE_STAGE) rs.referenceSpaceType = XR_REFERENCE_SPACE_TYPE_STAGE;  // floor level, like SteamVR
  LOGI("base space: %s", rs.referenceSpaceType == XR_REFERENCE_SPACE_TYPE_STAGE ? "stage" : "local");
  if (!XrOk(xrCreateReferenceSpace(session_, &rs, &base_space_), "base space")) return false;
  rs.referenceSpaceType = XR_REFERENCE_SPACE_TYPE_VIEW;
  if (!XrOk(xrCreateReferenceSpace(session_, &rs, &view_space_), "view space")) return false;

  uint32_t fn = 0;
  xrEnumerateSwapchainFormats(session_, 0, &fn, nullptr);
  std::vector<int64_t> formats(fn);
  xrEnumerateSwapchainFormats(session_, fn, &fn, formats.data());
  swapchain_format_ = fn ? formats[0] : GL_SRGB8_ALPHA8;
  for (auto f : formats)
    if (f == GL_SRGB8_ALPHA8) swapchain_format_ = f;
  InitActions();
  return CreateSwapchains(int(rec_width_), int(rec_height_));
}

void App::InitActions() {
  XrActionSetCreateInfo asi{XR_TYPE_ACTION_SET_CREATE_INFO};
  std::strcpy(asi.actionSetName, "newlink");
  std::strcpy(asi.localizedActionSetName, "NewLink");
  if (!XrOk(xrCreateActionSet(instance_, &asi, &action_set_), "xrCreateActionSet")) return;
  xrStringToPath(instance_, "/user/hand/left", &hand_path_[0]);
  xrStringToPath(instance_, "/user/hand/right", &hand_path_[1]);
  auto make = [&](XrAction* a, const char* name, XrActionType type) {
    XrActionCreateInfo ai{XR_TYPE_ACTION_CREATE_INFO};
    ai.actionType = type;
    std::strcpy(ai.actionName, name);
    std::strcpy(ai.localizedActionName, name);
    ai.countSubactionPaths = 2;
    ai.subactionPaths = hand_path_;
    XrOk(xrCreateAction(action_set_, &ai, a), name);
  };
  make(&a_grip_pose_, "grip_pose", XR_ACTION_TYPE_POSE_INPUT);
  make(&a_aim_pose_, "aim_pose", XR_ACTION_TYPE_POSE_INPUT);
  make(&a_trigger_, "trigger", XR_ACTION_TYPE_FLOAT_INPUT);
  make(&a_squeeze_, "squeeze", XR_ACTION_TYPE_FLOAT_INPUT);
  make(&a_stick_, "stick", XR_ACTION_TYPE_VECTOR2F_INPUT);
  make(&a_stick_click_, "stick_click", XR_ACTION_TYPE_BOOLEAN_INPUT);
  make(&a_stick_touch_, "stick_touch", XR_ACTION_TYPE_BOOLEAN_INPUT);
  make(&a_trigger_touch_, "trigger_touch", XR_ACTION_TYPE_BOOLEAN_INPUT);
  make(&a_btn_a_, "button_a", XR_ACTION_TYPE_BOOLEAN_INPUT);
  make(&a_btn_b_, "button_b", XR_ACTION_TYPE_BOOLEAN_INPUT);
  make(&a_btn_a_touch_, "button_a_touch", XR_ACTION_TYPE_BOOLEAN_INPUT);
  make(&a_btn_b_touch_, "button_b_touch", XR_ACTION_TYPE_BOOLEAN_INPUT);
  make(&a_thumbrest_touch_, "thumbrest_touch", XR_ACTION_TYPE_BOOLEAN_INPUT);
  make(&a_menu_, "menu", XR_ACTION_TYPE_BOOLEAN_INPUT);
  make(&a_haptic_, "haptic", XR_ACTION_TYPE_VIBRATION_OUTPUT);
  if (xr_.bd_controller && !xr_.battery_state) make(&a_battery_, "battery", XR_ACTION_TYPE_FLOAT_INPUT);

  auto suggest = [&](const nlv::ControllerProfile& profile, bool touch) {
    std::vector<XrActionSuggestedBinding> b;
    auto add = [&](XrAction a, const char* path) {
      XrPath p;
      if (XR_SUCCEEDED(xrStringToPath(instance_, path, &p))) b.push_back({a, p});
    };
    for (const char* h : {"left", "right"}) {
      std::string u = std::string("/user/hand/") + h;
      bool left = h[0] == 'l';
      add(a_grip_pose_, (u + "/input/grip/pose").c_str());
      add(a_aim_pose_, (u + "/input/aim/pose").c_str());
      add(a_trigger_, (u + "/input/trigger/value").c_str());
      add(a_trigger_touch_, (u + "/input/trigger/touch").c_str());
      add(a_squeeze_, (u + "/input/squeeze/value").c_str());
      add(a_stick_, (u + "/input/thumbstick").c_str());
      add(a_stick_click_, (u + "/input/thumbstick/click").c_str());
      add(a_stick_touch_, (u + "/input/thumbstick/touch").c_str());
      add(a_btn_a_, (u + (left ? "/input/x/click" : "/input/a/click")).c_str());
      add(a_btn_b_, (u + (left ? "/input/y/click" : "/input/b/click")).c_str());
      if (touch && profile.button_touch) {
        add(a_btn_a_touch_, (u + (left ? "/input/x/touch" : "/input/a/touch")).c_str());
        add(a_btn_b_touch_, (u + (left ? "/input/y/touch" : "/input/b/touch")).c_str());
      }
      if (touch && profile.thumbrest_touch) add(a_thumbrest_touch_, (u + "/input/thumbrest/touch").c_str());
      if (left || profile.menu_right) add(a_menu_, (u + "/input/menu/click").c_str());
      add(a_haptic_, (u + "/output/haptic").c_str());
    }
    const size_t without_battery = b.size();
    if (profile.battery && a_battery_)   // in PICO's own SDK, not in the Khronos registry
      for (const char* path : {"/user/hand/left/input/battery/value", "/user/hand/right/input/battery/value"}) add(a_battery_, path);
    XrPath pp;
    xrStringToPath(instance_, profile.path, &pp);
    XrInteractionProfileSuggestedBinding sb{XR_TYPE_INTERACTION_PROFILE_SUGGESTED_BINDING};
    sb.interactionProfile = pp;
    sb.countSuggestedBindings = uint32_t(b.size());
    sb.suggestedBindings = b.data();
    XrResult r = xrSuggestInteractionProfileBindings(instance_, &sb);
    if (XR_FAILED(r) && b.size() > without_battery) {   // never without the buttons because of it
      LOGE("bindings for %s: %d with the battery, tried without", profile.path, int(r));
      sb.countSuggestedBindings = uint32_t(without_battery);
      r = xrSuggestInteractionProfileBindings(instance_, &sb);
    }
    LOGI("bindings for %s%s: %d", profile.path, touch ? "" : " without button and thumb rest touch", int(r));
    return XR_SUCCEEDED(r);
  };
  // A runtime refuses the whole list for one path it does not know: then without the touch paths.
  for (const auto& p : nlv::ControllerProfiles(xr_))
    if (!suggest(p, true)) suggest(p, false);
  // Meta's eye tracker and PICO's face data give the gaze without it (SendGaze).
  const bool gaze_action = has_eye_gaze_ && !body_face_.fb_eyes_available() && !body_face_.pico_face_available();
  XrActionSetCreateInfo gsi{XR_TYPE_ACTION_SET_CREATE_INFO};
  std::strcpy(gsi.actionSetName, "newlink_gaze");
  std::strcpy(gsi.localizedActionSetName, "NewLink gaze");
  if (gaze_action && XrOk(xrCreateActionSet(instance_, &gsi, &gaze_set_), "gaze action set")) {
    // Its own set and profile, on /user/eyes_ext: the controllers' bindings stay as they are.
    XrActionCreateInfo ai{XR_TYPE_ACTION_CREATE_INFO};
    ai.actionType = XR_ACTION_TYPE_POSE_INPUT;
    std::strcpy(ai.actionName, "eye_gaze");
    std::strcpy(ai.localizedActionName, "Eye gaze");
    XrPath profile, path;
    if (XrOk(xrCreateAction(gaze_set_, &ai, &a_gaze_), "eye gaze action") &&
        XR_SUCCEEDED(xrStringToPath(instance_, "/interaction_profiles/ext/eye_gaze_interaction", &profile)) &&
        XR_SUCCEEDED(xrStringToPath(instance_, "/user/eyes_ext/input/gaze_ext/pose", &path))) {
      XrActionSuggestedBinding b{a_gaze_, path};
      XrInteractionProfileSuggestedBinding sb{XR_TYPE_INTERACTION_PROFILE_SUGGESTED_BINDING};
      sb.interactionProfile = profile;
      sb.countSuggestedBindings = 1;
      sb.suggestedBindings = &b;
      LOGI("bindings for eye gaze: %d", int(xrSuggestInteractionProfileBindings(instance_, &sb)));
      XrActionSpaceCreateInfo sc{XR_TYPE_ACTION_SPACE_CREATE_INFO};
      sc.action = a_gaze_;
      sc.poseInActionSpace.orientation.w = 1;
      xrCreateActionSpace(session_, &sc, &gaze_space_);
    }
  }

  for (int h = 0; h < 2; h++) {
    XrActionSpaceCreateInfo sc{XR_TYPE_ACTION_SPACE_CREATE_INFO};
    sc.subactionPath = hand_path_[h];
    sc.poseInActionSpace.orientation.w = 1;
    sc.action = a_grip_pose_;
    xrCreateActionSpace(session_, &sc, &grip_space_[h]);
    sc.action = a_aim_pose_;
    xrCreateActionSpace(session_, &sc, &aim_space_[h]);
  }
  XrActionSet sets[2] = {action_set_, gaze_set_};
  XrSessionActionSetsAttachInfo at{XR_TYPE_SESSION_ACTION_SETS_ATTACH_INFO};
  at.countActionSets = gaze_set_ ? 2 : 1;
  at.actionSets = sets;
  XrOk(xrAttachSessionActionSets(session_, &at), "xrAttachSessionActionSets");
}

// Where the eyes look for the frame at `time`, in the head's space: the foveated encoder's disc goes there. Sent even when the
// eyes are not tracked (flags 0). Sources, best first:
//   - XR_EXT_eye_gaze_interaction, when the runtime tracks it (orientation tracked bit): HTC, PICO Neo3 Pro Eye, Android
//     XR and any other headset with the standard extension;
//   - Meta's per-eye tracker (XR_FB_eye_tracking_social), both eyes averaged;
//   - PICO's face data: its eye-look weights (EyeLookUp/Down/In/Out of each eye), from the eye tracker. On a PICO 4
//     Pro the EXT gaze is only a fixed placeholder (identity, valid but never tracked), while these weights follow
//     the eyes. HTC's eye weights the same way, when its standard gaze is not tracked.
void App::SendGaze(XrTime time) {
  nlp::Gaze g{};
  g.time = time;
  int source = 0;
  XrSpaceLocation loc{XR_TYPE_SPACE_LOCATION};
  if (gaze_space_) {
    XrActionStatePose st{XR_TYPE_ACTION_STATE_POSE};
    XrActionStateGetInfo gi{XR_TYPE_ACTION_STATE_GET_INFO};
    gi.action = a_gaze_;
    constexpr XrSpaceLocationFlags kOk = XR_SPACE_LOCATION_ORIENTATION_VALID_BIT | XR_SPACE_LOCATION_ORIENTATION_TRACKED_BIT;
    if (XR_SUCCEEDED(xrGetActionStatePose(session_, &gi, &st)) && st.isActive &&
        XR_SUCCEEDED(xrLocateSpace(gaze_space_, view_space_, time, &loc)) && (loc.locationFlags & kOk) == kOk) {
      // The gaze looks along the pose's -z.
      const XrQuaternionf& q = loc.pose.orientation;
      g.dir[0] = -2 * (q.x * q.z + q.w * q.y);
      g.dir[1] = -2 * (q.y * q.z - q.w * q.x);
      g.dir[2] = -(1 - 2 * (q.x * q.x + q.y * q.y));
      g.flags = 1;
      source = 1;
    }
  }
  if (!source && body_face_.ReadEyeGaze(view_space_, time, g.dir)) {
    g.flags = 1;
    source = 3;
  }
  float lx, ly;
  if (!source && body_face_.ReadEyeLook(&lx, &ly)) {
    // Angles calibrated on PICO's own gaze (BodyFace::ReadEyeLook). `setprop debug.newlink.gaze_gain <percent>` scales
    // both. PICO renews them some 20 times a second: followed smoothly (time constant 30 ms) rather than in jumps.
    const float gain = gaze_gain_ / 100.0f;
    const float tx = std::max(-1.0f, std::min(1.0f, lx * gain)), ty = std::max(-1.0f, std::min(1.0f, ly * gain));
    const float a = look_init_ ? 1.0f - std::exp(-1.0f / (std::max(30.0f, refresh_hz_) * 0.03f)) : 1.0f;
    look_init_ = true;
    look_x_ += (tx - look_x_) * a;
    look_y_ += (ty - look_y_) * a;
    const float yaw = look_x_, pitch = look_y_;
    g.dir[0] = std::sin(yaw) * std::cos(pitch);
    g.dir[1] = std::sin(pitch);
    g.dir[2] = -std::cos(yaw) * std::cos(pitch);
    g.flags = 1;
    source = 2;
  }
  if (source != gaze_log_state_) {
    gaze_log_state_ = source;
    LOGI("eye gaze: from %s", source == 1 ? "the OpenXR eye gaze" : source == 2 ? "PICO's eye-look weights"
                              : source == 3 ? "Meta's eye tracker" : "nowhere (not tracked)");
  }
  if (source && ++gaze_log_n_ % 900 == 0) LOGI("eye gaze: direction %.3f %.3f %.3f", g.dir[0], g.dir[1], g.dir[2]);
  net_.Send(nlp::kGaze, &g, sizeof g);
}

void App::TestTracking(XrTime time) {
  const int64_t now = NowNs();
  if (now - test_tracking_read_ns_ > 1000000000) {
    test_tracking_read_ns_ = now;
    char p[PROP_VALUE_MAX] = "";
    const uint32_t want = __system_property_get("debug.newlink.tracking", p) > 0 ? uint32_t(std::atoi(p)) : 0u;
    if (want != test_tracking_) LOGI("test tracking: flags 0x%x", want);
    // Applied again each second: the trackers stop with the session, and Configure only starts what is missing.
    if (want || want != test_tracking_) body_face_.Configure(want);
    test_tracking_ = want;
  }
  if (!test_tracking_) return;
  nlp::Face face;
  const bool got_face = body_face_.ReadFace(view_space_, time, &face);
  float gaze[3];
  const bool got_gaze = body_face_.ReadEyeGaze(view_space_, time, gaze);
  nlp::Hands hands;
  const bool got_hands = body_face_.ReadHands(base_space_, time, &hands);
  if (now - test_tracking_log_ns_ < 1000000000) return;
  test_tracking_log_ns_ = now;
  if (got_face)
    LOGI("test tracking: face source %u flags 0x%x, w[0..5] %.2f %.2f %.2f %.2f %.2f %.2f, eyes L %.2f %.2f %.2f R %.2f %.2f %.2f",
         face.source, face.flags, face.weights[0], face.weights[1], face.weights[2], face.weights[3], face.weights[4],
         face.weights[5], face.eye_dir[0][0], face.eye_dir[0][1], face.eye_dir[0][2], face.eye_dir[1][0],
         face.eye_dir[1][1], face.eye_dir[1][2]);
  if (got_gaze) LOGI("test tracking: gaze %.3f %.3f %.3f", gaze[0], gaze[1], gaze[2]);
  if (got_hands)
    LOGI("test tracking: hands L %u R %u, right index tip %.3f %.3f %.3f", hands.flags[0], hands.flags[1],
         hands.joints[1][XR_HAND_JOINT_INDEX_TIP_EXT].pose[4], hands.joints[1][XR_HAND_JOINT_INDEX_TIP_EXT].pose[5],
         hands.joints[1][XR_HAND_JOINT_INDEX_TIP_EXT].pose[6]);
}

bool App::MakeSwapchain(Swapchain& sc, int w, int h) {
  {
    XrSwapchainCreateInfo ci{XR_TYPE_SWAPCHAIN_CREATE_INFO};
    ci.usageFlags = XR_SWAPCHAIN_USAGE_COLOR_ATTACHMENT_BIT | XR_SWAPCHAIN_USAGE_SAMPLED_BIT;
    ci.format = swapchain_format_;
    ci.sampleCount = 1;
    ci.width = uint32_t(w);
    ci.height = uint32_t(h);
    ci.faceCount = ci.arraySize = ci.mipCount = 1;
    if (!XrOk(xrCreateSwapchain(session_, &ci, &sc.handle), "xrCreateSwapchain")) return false;
    sc.width = w;
    sc.height = h;
    uint32_t n = 0;
    xrEnumerateSwapchainImages(sc.handle, 0, &n, nullptr);
    sc.images.assign(n, {XR_TYPE_SWAPCHAIN_IMAGE_OPENGL_ES_KHR});
    xrEnumerateSwapchainImages(sc.handle, n, &n, reinterpret_cast<XrSwapchainImageBaseHeader*>(sc.images.data()));
    sc.fbos.assign(n, 0);
    glGenFramebuffers(GLsizei(n), sc.fbos.data());
    for (uint32_t i = 0; i < n; i++) {
      glBindFramebuffer(GL_FRAMEBUFFER, sc.fbos[i]);
      glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, sc.images[i].image, 0);
    }
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
  }
  return true;
}

bool App::CreateSwapchains(int w, int h) {
  DestroySwapchains();
  for (auto& sc : swapchains_)
    if (!MakeSwapchain(sc, w, h)) return false;
  LOGI("swapchains %dx%d", w, h);
  return true;
}

void App::DestroySwapchains() {
  for (auto& sc : swapchains_) {
    if (!sc.fbos.empty()) glDeleteFramebuffers(GLsizei(sc.fbos.size()), sc.fbos.data());
    if (sc.handle) xrDestroySwapchain(sc.handle);
    sc = Swapchain{};
  }
}

void App::ReleaseVideo(int eye) {
  EyeVideo& v = video_[eye];
  if (v.egl_image != EGL_NO_IMAGE_KHR) eglDestroyImageKHR_(display_, v.egl_image);
  v.egl_image = EGL_NO_IMAGE_KHR;
  if (v.image) AImage_delete(v.image);
  v.image = nullptr;
}

void App::RetireVideo(int eye) {
  EyeVideo& v = video_[eye];
  if (!v.image) return ReleaseVideo(eye);
  RetiredVideo r;
  r.image = v.image;
  r.egl_image = v.egl_image;
  r.fence = glFenceSync(GL_SYNC_GPU_COMMANDS_COMPLETE, 0);
  glFlush();
  if (!r.fence) glFinish();   // no fence: wait here rather than tear
  retired_.push_back(r);
  v.image = nullptr;
  v.egl_image = EGL_NO_IMAGE_KHR;
}

void App::ReapRetired(bool wait) {
  for (size_t i = 0; i < retired_.size();) {
    RetiredVideo& r = retired_[i];
    if (r.fence) {
      GLenum s = glClientWaitSync(r.fence, GL_SYNC_FLUSH_COMMANDS_BIT, wait ? 100000000 : 0);
      if (!wait && s == GL_TIMEOUT_EXPIRED) { i++; continue; }
      glDeleteSync(r.fence);
    }
    if (r.egl_image != EGL_NO_IMAGE_KHR) eglDestroyImageKHR_(display_, r.egl_image);
    if (r.image) AImage_delete(r.image);
    retired_.erase(retired_.begin() + long(i));
  }
}

// Once per display frame. The two eyes are decoded separately and their pictures of one frame are ready a few
// milliseconds apart: switching each eye as soon as its own picture is there shows the left eye one moment and the
// right eye the previous one for a display frame, which looks like tearing when the whole picture moves (turning
// with the stick: reprojection follows the head, not the game's turn). Both eyes therefore switch together, to a
// frame both have decoded.
void App::UpdateVideoPair() {
  const bool shown = video_[0].image && video_[1].image;
  if (!pair_eyes_) {
    // Previous behaviour: each eye on its own, never going back behind the frame the other one shows.
    for (int e = 0; e < 2; e++) {
      const EyeVideo& other = video_[1 - e];
      uint32_t min_frame = other.image ? other.pose.frame : 0;
      if (video_[e].image && int32_t(video_[e].pose.frame + 1 - min_frame) > 0) min_frame = video_[e].pose.frame + 1;
      if (UpdateVideo(e, min_frame, keep_frames_)) {
        if (e == 0) CountSlack(video_[0].pose.ready_ns);
      } else if (e == 0 && video_[0].image) {
        empty_++;
      }
    }
    return;
  }
  decoders_[0].Queued(&queued_[0]);
  decoders_[1].Queued(&queued_[1]);
  const uint32_t after = shown ? video_[0].pose.frame : 0;
  both_.clear();
  for (uint32_t f : queued_[0])
    if ((!shown || int32_t(f - after) > 0) && std::find(queued_[1].begin(), queued_[1].end(), f) != queued_[1].end())
      both_.push_back(f);
  if (both_.empty()) {
    if (shown) {
      empty_++;
      if (!queued_[0].empty() || !queued_[1].empty()) eye_wait_++;
    }
    // A decoder that lost a picture for good (decode error) leaves frames only one eye has: once one queue is full,
    // the older pictures there are of no use and the next common frame follows; nothing else to do now.
    return;
  }
  // Like AcquireNext's jitter buffer: at most `keep` common frames left waiting behind the one shown.
  const size_t pick = both_.size() > size_t(keep_frames_) + 1 ? both_.size() - keep_frames_ - 1 : 0;
  const uint32_t target = both_[pick];
  const bool left = UpdateVideo(0, target, 64), right = UpdateVideo(1, target, 64);
  if (left && right) CountSlack(std::max(video_[0].pose.ready_ns, video_[1].pose.ready_ns));
}

bool App::UpdateVideo(int eye, uint32_t min_frame, uint32_t keep) {
  FramePose pose;
  AImage* img = decoders_[eye].AcquireNext(&pose, min_frame, keep);
  if (!img) return false;
  AHardwareBuffer* hb = nullptr;
  if (AImage_getHardwareBuffer(img, &hb) != AMEDIA_OK || !hb) {
    AImage_delete(img);
    return false;
  }
  EGLClientBuffer cb = eglGetNativeClientBufferANDROID_(hb);
  const EGLint attrs[] = {EGL_IMAGE_PRESERVED_KHR, EGL_TRUE, EGL_NONE};
  EGLImageKHR ei = eglCreateImageKHR_(display_, EGL_NO_CONTEXT, EGL_NATIVE_BUFFER_ANDROID, cb, attrs);
  if (ei == EGL_NO_IMAGE_KHR) {
    AImage_delete(img);
    return false;
  }
  RetireVideo(eye);   // the previous picture goes back to the decoder once the GPU has finished reading it
  EyeVideo& v = video_[eye];
  v.image = img;
  v.egl_image = ei;
  v.pose = pose;
  if (eye == 1 && pose.ready_ns && video_[0].pose.ready_ns && video_[0].pose.frame == pose.frame) {
    eye_in_gap_ns_ += std::abs(pose.queued_ns - video_[0].pose.queued_ns);
    eye_out_gap_ns_ += std::abs(pose.ready_ns - video_[0].pose.ready_ns);
    eye_gaps_++;
  }
  // Decoders round the buffer up (2000 x 1040 comes in 2016 x 1056 on a PICO 4 Pro) and a texture covers all of it.
  AHardwareBuffer_Desc d{};
  AHardwareBuffer_describe(hb, &d);
  v.used[0] = d.width > cfg_.width ? float(cfg_.width) / float(d.width) : 1;
  v.used[1] = d.height > cfg_.height ? float(cfg_.height) / float(d.height) : 1;
  glBindTexture(GL_TEXTURE_EXTERNAL_OES, v.texture);
  glTexParameteri(GL_TEXTURE_EXTERNAL_OES, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
  glTexParameteri(GL_TEXTURE_EXTERNAL_OES, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
  glTexParameteri(GL_TEXTURE_EXTERNAL_OES, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
  glTexParameteri(GL_TEXTURE_EXTERNAL_OES, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
  glEGLImageTargetTexture2DOES_(GL_TEXTURE_EXTERNAL_OES, ei);
  if (eye == 0) frames_shown_++;
  return true;
}

// How long the picture shown now had been ready. Of the two eyes, the later one: they are shown together, and the PC's
// frame sync would otherwise time its frames on the first, which left the second no margin.
void App::CountSlack(int64_t ready_ns) {
  if (!ready_ns) return;
  const double slack = double(NowNs() - ready_ns) / 1e6;
  slack_sum_ += slack;
  display_sum_ms_ += std::clamp(double(display_time_ - ready_ns) / 1e6, 0.0, 200.0);
  slack_n_++;
  slacks_.push_back(float(slack));
  if (slack < slack_min_) slack_min_ = slack;
}

// The left hand: its controller, else the bare hand (tracked when the PC or a home in VR asks for hands).
bool App::LeftHand(const nlp::Tracking& t, XrTime time, XrVector3f* at) {
  constexpr XrSpaceLocationFlags kPosition = XR_SPACE_LOCATION_POSITION_VALID_BIT;
  if (t.hand[0].flags & 1) {   // located again: the pose in t is the PC's, further ahead
    XrSpaceLocation l{XR_TYPE_SPACE_LOCATION};
    if (XR_FAILED(xrLocateSpace(grip_space_[0], base_space_, time, &l)) || !(l.locationFlags & kPosition)) return false;
    *at = l.pose.position;
    return true;
  }
  nlp::Hands hands;
  if (!body_face_.ReadHands(base_space_, time, &hands) || !hands.flags[0]) return false;
  const nlp::HandJoint& palm = hands.joints[0][XR_HAND_JOINT_PALM_EXT];
  if (!(palm.flags & kPosition)) return false;
  *at = GetPose(palm.pose).position;
  return true;
}

// The overlay's next second. Counted whether or not it is shown: turned on, it has its last minute at once.
void App::AddPerformance(const nlp::Stats& s, float secs, float display_ms) {
  const float receive_ms = s.frames_received ? receive_ns_.exchange(0) / 1e6f * 2 / s.frames_received : 0;   // both eyes'
  if (!s.frames_received) {
    if (!performance_.samples().empty()) performance_.Clear();
    return;
  }
  nlp::Performance pc;
  perf::Sample p;
  {
    std::lock_guard<std::mutex> l(pc_performance_mu_);
    pc = pc_performance_;
    p.pc = pc_performance_ns_ && NowNs() - pc_performance_ns_ < 3000000000;
  }
  if (!p.pc) pc = {};
  p.fps = s.frames_shown / secs;
  p.hz = display_hz_;
  p.loop_hz = s.loop_hz;
  p.mbps = s.network_kbps / 1000;
  p.lost = int(s.frames_replaced / secs + 0.5f);
  p.latency = perf::Split(latency_ns_ / 1e6f, pc.encode_ms, p.pc ? pc.network_ms + receive_ms : 0, s.decode_ms, display_ms);
  const DeviceState d = device_.Get();
  p.battery = d.battery_pct;
  p.temp_dc = d.battery_temp_dc;
  p.wifi_mhz = d.wifi_mhz;
  p.wifi_mbps = d.wifi_rx_mbps;
  p.wifi_dbm = d.wifi_rssi_dbm;
  p.width = int(cfg_.width);
  p.hevc = cfg_.codec == nlp::kHevc;
  p.game_fps = pc.game_fps;
  p.target_mbps = pc.target_mbps;
  p.encoder = pc.encoder;
  performance_.Add(p);
  perf::SharedLog().Add(p, std::time(nullptr));
}

void App::ApplyPendingConfig() {
  nlp::StreamConfig c;
  const bool restart = restart_decoders_.exchange(false);
  {
    std::lock_guard<std::mutex> l(cfg_mu_);
    if (!cfg_pending_ && !restart) return;
    c = cfg_pending_ ? pending_cfg_ : cfg_;
    cfg_pending_ = false;
  }
  if (restart) {
    LOGI("stream: a decoder stopped taking pictures, restarting the decoders");
    video_ready_ = false;   // a full restart below, not the same-format shortcut
  }
  // The PC sends its configuration again for colours, sharpening, the field of view...: with the same picture format
  // the decoders keep running (restarting them blanked the picture and closed the menu). Not after a disconnection,
  // which clears video_ready_: a PC that comes back starts its frames again.
  if (video_ready_ && c.mode == cfg_.mode && c.codec == cfg_.codec && c.width == cfg_.width && c.height == cfg_.height &&
      c.fps == cfg_.fps && c.output_size == cfg_.output_size && c.warp_center == cfg_.warp_center &&
      c.warp_edge == cfg_.warp_edge && c.fovea_low == cfg_.fovea_low && c.fovea_inset == cfg_.fovea_inset && c.super_resolution == cfg_.super_resolution) {
    cfg_ = c;
    want_audio_ = c.audio;
    ConfigureTracking(c.tracking);
    return;
  }
  video_ready_ = false;
  std::lock_guard<std::mutex> l(dec_mu_);
  ReapRetired(true);   // their buffers belong to the decoders' image readers
  for (int e = 0; e < 2; e++) {
    ReleaseVideo(e);
    decoders_[e].Stop();
  }
  LOGI("stream: codec %u, %ux%u per eye, %.0f fps, %u kb/s, sharpening %d%%", c.codec, c.width, c.height, c.fps,
       c.bitrate_kbps, c.sharpen ? int(c.sharpen) - 1 : -1);
  if (c.width == 0 || c.height == 0 || c.width > 8192 || c.height > 8192) return;
  if (c.mode == nlp::kModeDesktop) {
    // One picture, the PC's screen, drawn into the virtual screen's own swapchain; the eyes keep theirs for the room.
    if (int(c.width) != desktop_sc_.width || int(c.height) != desktop_sc_.height) {
      if (desktop_sc_.handle) {
        for (GLuint f : desktop_sc_.fbos) glDeleteFramebuffers(1, &f);
        xrDestroySwapchain(desktop_sc_.handle);
        desktop_sc_ = Swapchain{};
      }
      MakeSwapchain(desktop_sc_, int(c.width), int(c.height));
    }
    if (cfg_.mode != nlp::kModeDesktop) desktop_placed_ = false;   // entering desktop mode: in front of the user
    warp_ = nlp::EdgeWarp{};
    fovea_ = nlp::Fovea{};
    LOGI("desktop: %ux%u, %.0f fps", c.width, c.height, c.fps);
    bool ok = decoders_[0].Start(c.codec, int(c.width), int(c.height), c.fps);
    cfg_ = c;
    want_audio_ = c.audio;
    pointer_sent_ = nlp::Pointer{-1, -1, 0, 0, 0};
    video_ready_ = ok;
    if (ok) net_.Send(nlp::kKeyFrameRequest, nullptr, 0);
    return;
  }
  // A picture smaller than the PC's render (output_size) is upscaled: by PICO's compositor when it offers super
  // resolution (the swapchain then keeps the decoded size), else by our shader into an output_size swapchain.
  {
    char p[PROP_VALUE_MAX] = "";
    // The PC's choice (kSrOff, kSrGsr, kSrNgsr), NGSR when it sends none.
    pico_sr_ = c.super_resolution >= nlp::kSrOff && c.super_resolution <= nlp::kSrNgsr ? c.super_resolution - 1 : 2;
    if (__system_property_get("debug.newlink.sr", p) > 0 && p[0] >= '0' && p[0] <= '2') pico_sr_ = uint32_t(p[0] - '0');
    sr_expanded_ = !(__system_property_get("debug.newlink.sr_up", p) > 0 && p[0] == '0');
  }
  LOGI("super resolution: %s", !xr_.pico_layer_settings ? "not offered by the runtime" : pico_sr_ == 2 ? "NGSR" : pico_sr_ == 1 ? "GSR" : "off");
  fovea_ = c.output_size <= 8192 ? nlp::Fovea{int(c.output_size), int(c.fovea_low), int(c.fovea_inset)} : nlp::Fovea{};
  if (!fovea_.on() || fovea_.width() != int(c.width) || fovea_.height() != int(c.height)) fovea_ = nlp::Fovea{};
  const bool smaller = fovea_.on() || (c.output_size > c.width && c.output_size <= 8192);
  warp_ = smaller && !fovea_.on() ? nlp::EdgeWarp::Make(c.warp_center, c.warp_edge, float(c.width) / float(c.output_size)) : nlp::EdgeWarp{};
  const bool compositor_sr = smaller && !warp_.on && !fovea_.on() && PicoSuperResolution();
  const int out_w = smaller && !compositor_sr ? int(c.output_size) : int(c.width);
  const int out_h = smaller && !compositor_sr ? int(c.output_size) : int(c.height);
  if ((out_w != swapchains_[0].width || out_h != swapchains_[0].height) && !CreateSwapchains(out_w, out_h)) {
    // A size the runtime refuses: back to its own, without video, instead of drawing into no swapchain.
    LOGE("stream: no %dx%d swapchain on this headset", out_w, out_h);
    CreateSwapchains(int(rec_width_), int(rec_height_));
    return;
  }
  if (compositor_sr) LOGI("upscaling %ux%u to %u per eye: PICO compositor, %s", c.width, c.height, c.output_size, pico_sr_ == 2 ? "NGSR" : "GSR");
  else if (fovea_.on())
    LOGI("foveated: %ux%u, the view at %d px and an inset of %d px, drawn at %dx%d per eye%s", c.width, c.height, fovea_.low, fovea_.inset,
         out_w, out_h, sr_expanded_ && PicoSuperResolution() ? ", then PICO compositor super resolution" : "");
  else if (warp_.on)
    LOGI("edge compression: %ux%u expanded to %dx%d per eye, centre at %.0f%% density%s", c.width, c.height, out_w, out_h,
         warp_.k * 100, sr_expanded_ && PicoSuperResolution() ? ", then PICO compositor super resolution" : "");
  else if (smaller) LOGI("upscaling %ux%u to %dx%d per eye: shader", c.width, c.height, out_w, out_h);
  bool ok = decoders_[0].Start(c.codec, int(c.width), int(c.height), c.fps) &&
            decoders_[1].Start(c.codec, int(c.width), int(c.height), c.fps);
  if (xrRequestDisplayRefreshRateFB_ && c.fps > 0) {   // refused: the headset keeps its rate, which the PC follows (HeadsetInfo)
    const XrResult r = c.fps <= nlc::kMaxRefreshHz ? xrRequestDisplayRefreshRateFB_(session_, c.fps) : XR_ERROR_DISPLAY_REFRESH_RATE_UNSUPPORTED_FB;
    LOGI("display rate %.0f Hz: %d", c.fps, int(r));
  }
  cfg_ = c;
  want_audio_ = c.audio;
  ConfigureTracking(c.tracking);
  video_ready_ = ok;
  if (ok) net_.Send(nlp::kKeyFrameRequest, nullptr, 0);
}

void App::OnMessage(uint8_t type, const uint8_t* data, size_t size) {
  switch (type) {
    case nlp::kStreamConfig:
      if (size >= offsetof(nlp::StreamConfig, mode) + sizeof(uint32_t)) {
        // The desktop shows in the window, and here only when the window handed it over ("Big screen"): any other
        // desktop streamer that reached this activity is told to stop.
        uint32_t mode = 0;
        std::memcpy(&mode, data + offsetof(nlp::StreamConfig, mode), sizeof mode);
        if (mode == nlp::kModeDesktop && control_.Get().launch_target != nlc::kDesktop) {
          LOGI("stream: a desktop stream reached the SteamVR activity, closing it");
          nlp::DesktopCommand dc{nlp::kDesktopQuit};
          net_.Send(nlp::kDesktopCommand, &dc, sizeof dc);
          break;
        }
      }
      if (size >= offsetof(nlp::StreamConfig, fov)) {   // older PCs send no field of view
        std::lock_guard<std::mutex> l(cfg_mu_);
        pending_cfg_ = nlp::StreamConfig{};
        std::memcpy(&pending_cfg_, data, std::min(size, sizeof pending_cfg_));
        cfg_pending_ = true;
      }
      break;
    case nlp::kAudioSettings:
      if (size >= sizeof(nlp::AudioSettings)) {
        nlp::AudioSettings a;
        std::memcpy(&a, data, sizeof a);
        pc_audio_volume_ = int(std::min<uint32_t>(a.volume, 100));
        pc_audio_mic_ = a.mic != 0;
        pc_audio_pending_ = true;
        LOGI("audio settings from the PC: volume %u%%, microphone %s", a.volume, a.mic ? "on" : "muted");
      }
      break;
    case nlp::kTrackingRequest:
      if (size >= sizeof(uint32_t)) {
        uint32_t f = 0;
        std::memcpy(&f, data, sizeof f);
        tracking_request_ = int64_t(f);
      }
      break;
    case nlp::kSpaceWarp:
      if (size >= sizeof(uint32_t)) {
        uint32_t on = 0;
        std::memcpy(&on, data, sizeof on);
        space_warp_asked_ = on != 0;
      }
      break;
    case nlp::kFingerRange:
      if (size >= sizeof(uint32_t)) {
        uint32_t r = 0;
        std::memcpy(&r, data, sizeof r);
        finger_range_ = r;
      }
      break;
    case nlp::kVideo: {
      if (size < sizeof(nlp::VideoHeader) || !video_ready_) break;
      nlp::VideoHeader h;
      std::memcpy(&h, data, sizeof h);
      if (h.eye > 1) break;
      frames_received_++;
      receive_ns_ += net_.receive_ns;
      std::lock_guard<std::mutex> l(dec_mu_);
      const bool taken = !video_ready_ || decoders_[h.eye].Submit(h, data + sizeof h, size - sizeof h);
      refused_in_a_row_[h.eye] = taken ? 0 : refused_in_a_row_[h.eye] + 1;
      if (refused_in_a_row_[h.eye] >= 45) {   // half a second of refusals
        refused_in_a_row_[h.eye] = 0;
        restart_decoders_ = true;
      }
      if (!taken) {
        // Dropped (decoder busy): the next frames refer to it, so ask for a key frame, at most every 200 ms.
        int64_t now = NowNs();
        if (now - last_key_request_ns_ > 200000000) {
          last_key_request_ns_ = now;
          key_asked_++;
          net_.Send(nlp::kKeyFrameRequest, nullptr, 0);
        }
      }
      break;
    }
    case nlp::kPerformance:
      if (size >= sizeof(nlp::Performance)) {
        std::lock_guard<std::mutex> l(pc_performance_mu_);
        std::memcpy(&pc_performance_, data, sizeof pc_performance_);
        char* name = pc_performance_.encoder;
        name[sizeof pc_performance_.encoder - 1] = 0;
        for (; *name; name++) if (*name < 32 || *name > 126) *name = '?';   // Java refuses broken UTF-8
        pc_performance_ns_ = NowNs();
      }
      break;
    case nlp::kDesktopInfo:
      if (size >= sizeof(nlp::DesktopInfo)) {
        std::lock_guard<std::mutex> l(desktop_mu_);
        std::memcpy(&desktop_info_, data, sizeof desktop_info_);
        desktop_info_.name[sizeof desktop_info_.name - 1] = 0;
      }
      break;
    case nlp::kAudio:
      if (size >= sizeof(nlp::AudioHeader)) {
        nlp::AudioHeader h;
        std::memcpy(&h, data, sizeof h);
        size_t frames = (size - sizeof h) / 4;
        if (h.channels == 2 && frames) audio_out_.Push(reinterpret_cast<const int16_t*>(data + sizeof h), frames);
      }
      break;
    case nlp::kHaptics:
      if (size >= sizeof(nlp::Haptics)) {
        nlp::Haptics hp;
        std::memcpy(&hp, data, sizeof hp);
        std::lock_guard<std::mutex> l(haptic_mu_);
        haptics_.push_back(hp);
      }
      break;
    case nlp::kPing:
      if (size >= sizeof(nlp::Ping)) {
        nlp::Pong p{};
        std::memcpy(&p.pc_time_ns, data, 8);  // headset_time stays 0 in this prototype
        net_.Send(nlp::kPong, &p, sizeof p);
      }
      break;
    default:
      break;
  }
}

void App::SendInfoIfChanged(const XrView* views, const XrFrameState& fs) {
  nlp::HeadsetInfo info{};
  info.magic = nlp::kMagic;
  info.version = nlp::kVersion;
  info.recommended_width = rec_width_;
  info.recommended_height = rec_height_;
  if (display_hz_ > 0) refresh_hz_ = std::round(display_hz_) / (SpaceWarpOn() ? 2 : 1);
  info.refresh_hz = refresh_hz_;
  for (int e = 0; e < 2; e++) {
    info.fov[e][0] = views[e].fov.angleLeft;
    info.fov[e][1] = views[e].fov.angleRight;
    info.fov[e][2] = views[e].fov.angleUp;
    info.fov[e][3] = views[e].fov.angleDown;
    info.eye_offset[e][0] = views[e].pose.position.x;
    info.eye_offset[e][1] = views[e].pose.position.y;
    info.eye_offset[e][2] = views[e].pose.position.z;
  }
  info.codecs = kDecoderCodecs;
  // `setprop debug.newlink.round 0` asks for the square edge compression, for comparisons.
  char round_off[PROP_VALUE_MAX] = "";
  if (!(__system_property_get("debug.newlink.round", round_off) > 0 && round_off[0] == '0')) info.flags |= nlp::kInfoRoundWarp;
  info.flags |= nlp::kInfoFovea;
  // When the runtime sharpens the video (PICO's super resolution, Meta's compositor filter), our shader stays light:
  // the PC sharpens instead.
  // The PC's own setting gives the strength: the menu's is greyed then.
  if (RuntimeSharpens()) info.flags |= nlp::kInfoSharpenOnPc;
  std::strncpy(info.name, device_name_.c_str(), sizeof info.name - 1);
  bool changed = !info_sent_ || resend_info_.exchange(false) || info.refresh_hz != sent_info_.refresh_hz ||
                 info.flags != sent_info_.flags;
  for (int e = 0; e < 2 && !changed; e++)
    for (int k = 0; k < 4; k++)
      if (std::fabs(info.fov[e][k] - sent_info_.fov[e][k]) > 0.002f) changed = true;
  for (int e = 0; e < 2 && !changed; e++)
    for (int k = 0; k < 3; k++)
      if (std::fabs(info.eye_offset[e][k] - sent_info_.eye_offset[e][k]) > 0.0005f) changed = true;
  if (changed && net_.Send(nlp::kHeadsetInfo, &info, sizeof info)) {
    if (!info_sent_) SendAudioSettings(false);   // tells the PC this app shares the volume and microphone
    sent_info_ = info;
    info_sent_ = true;
    LOGI("headset info: %.0f Hz, fov L %.3f %.3f %.3f %.3f, IPD %.4f", info.refresh_hz, info.fov[0][0], info.fov[0][1],
         info.fov[0][2], info.fov[0][3], std::fabs(info.eye_offset[1][0] - info.eye_offset[0][0]));
    for (int e = 0; e < 2; e++)
      LOGI("eye %d: offset %.4f %.4f %.4f, rotation %.4f %.4f %.4f %.4f", e, views[e].pose.position.x,
           views[e].pose.position.y, views[e].pose.position.z, views[e].pose.orientation.x, views[e].pose.orientation.y,
           views[e].pose.orientation.z, views[e].pose.orientation.w);
  }
}

// Called once per display frame, after the pictures are updated: when a new picture is shown, its pose was sampled
// for pose_time = (display time then + horizon then); it is on screen at this display time, so the full pipeline
// latency is (display time - pose_time + horizon). The horizon follows it, smoothed.
void App::UpdatePrediction(const XrFrameState& fs) {
  const FramePose& p = video_[0].pose;
  if (!video_[0].image || p.frame == last_shown_frame_ || p.pose_time <= 0) return;
  last_shown_frame_ = p.frame;
  {
    XrSpaceLocation now{XR_TYPE_SPACE_LOCATION};
    if (XR_SUCCEEDED(xrLocateSpace(view_space_, base_space_, fs.predictedDisplayTime, &now))) {
      XrPosef r = GetPose(p.pose);
      float dx = r.position.x - now.pose.position.x, dy = r.position.y - now.pose.position.y,
            dz = r.position.z - now.pose.position.z;
      miss_mm_ = std::max(miss_mm_, std::sqrt(dx * dx + dy * dy + dz * dz) * 1000.0f);
      const XrQuaternionf &a = r.orientation, &b = now.pose.orientation;
      float d = std::fabs(a.x * b.x + a.y * b.y + a.z * b.z + a.w * b.w);
      miss_deg_ = std::max(miss_deg_, 2.0f * std::acos(std::min(1.0f, d)) * 57.29578f);
    }
  }
  int64_t lat = int64_t(fs.predictedDisplayTime) - p.pose_time + horizon_ns_;
  if (lat < 0 || lat > 200000000) return;   // stale or from an earlier session
  latency_ns_ = latency_ns_ ? latency_ns_ + (lat - latency_ns_) / 20 : lat;
  horizon_ns_ = std::min<int64_t>(100000000, latency_ns_ * int64_t(predict_pct_) / 100);
}

bool App::PredictHead(XrTime display, int64_t ahead_ns, const XrSpaceLocation& head, XrSpaceLocation* out,
                      XrSpaceVelocity* vel) {
  constexpr XrTime kStep = 10'000'000;   // 10 ms
  const XrSpaceLocationFlags ok = XR_SPACE_LOCATION_ORIENTATION_VALID_BIT | XR_SPACE_LOCATION_POSITION_VALID_BIT;
  XrSpaceLocation before{XR_TYPE_SPACE_LOCATION};
  if ((head.locationFlags & ok) != ok || XR_FAILED(xrLocateSpace(view_space_, base_space_, display - kStep, &before)) ||
      (before.locationFlags & ok) != ok)
    return false;
  float lin[3], ang[3];
  TurnRate(before.pose, head.pose, kStep * 1e-9f, lin, ang);
  const float s = float(ahead_ns) * 1e-9f;
  XrSpaceLocation p = head;
  p.pose.position = {head.pose.position.x + lin[0] * s, head.pose.position.y + lin[1] * s,
                     head.pose.position.z + lin[2] * s};
  // The turn of `s` seconds at this rate, applied in the base space (turn * orientation).
  const float w = std::sqrt(ang[0] * ang[0] + ang[1] * ang[1] + ang[2] * ang[2]), half = 0.5f * w * s;
  const float k = w > 1e-6f ? std::sin(half) / w : 0.5f * s;
  const XrQuaternionf r{ang[0] * k, ang[1] * k, ang[2] * k, std::cos(half)}, &q = head.pose.orientation;
  p.pose.orientation = {r.w * q.x + r.x * q.w + r.y * q.z - r.z * q.y, r.w * q.y - r.x * q.z + r.y * q.w + r.z * q.x,
                        r.w * q.z + r.x * q.y - r.y * q.x + r.z * q.w, r.w * q.w - r.x * q.x - r.y * q.y - r.z * q.z};
  p.next = nullptr;
  *out = p;
  *vel = XrSpaceVelocity{XR_TYPE_SPACE_VELOCITY};
  vel->velocityFlags = XR_SPACE_VELOCITY_LINEAR_VALID_BIT | XR_SPACE_VELOCITY_ANGULAR_VALID_BIT;
  vel->linearVelocity = {lin[0], lin[1], lin[2]};
  vel->angularVelocity = {ang[0], ang[1], ang[2]};
  return true;
}

nlp::Tracking App::ReadTracking(XrTime target, XrTime display, const XrSpaceLocation& head,
                                 const XrSpaceVelocity& head_vel) {
  nlp::Tracking t{};
  t.time = target;
  const XrSpaceLocationFlags pose_ok = XR_SPACE_LOCATION_ORIENTATION_VALID_BIT | XR_SPACE_LOCATION_POSITION_VALID_BIT;
  if ((head.locationFlags & pose_ok) == pose_ok) t.head_flags |= 1;
  if (recenter_flip_) t.head_flags |= nlp::kHeadRecenter;
  // Tracking statistics: frames where the runtime only estimates the head (not tracked), and the largest change of
  // head position between two frames.
  if (!(head.locationFlags & XR_SPACE_LOCATION_POSITION_TRACKED_BIT)) head_untracked_++;
  if (!(head.locationFlags & XR_SPACE_LOCATION_ORIENTATION_TRACKED_BIT)) head_rot_untracked_++;
  {
    const XrVector3f& p = head.pose.position;
    if (have_last_head_) {
      float dx = p.x - last_head_.x, dy = p.y - last_head_.y, dz = p.z - last_head_.z;
      float d = std::sqrt(dx * dx + dy * dy + dz * dz) * 1000.0f;
      if (d > head_jump_mm_) head_jump_mm_ = d;
    }
    if (have_last_head_) {
      const XrQuaternionf &a = head.pose.orientation, &b = last_head_q_;
      float d = std::fabs(a.x * b.x + a.y * b.y + a.z * b.z + a.w * b.w);
      head_turn_deg_ = std::max(head_turn_deg_, 2.0f * std::acos(std::min(1.0f, d)) * 57.29578f);
    }
    last_head_q_ = head.pose.orientation;
    last_head_ = p;
    have_last_head_ = true;
  }
  PutPose(t.head, head.pose);
  if (head_vel.velocityFlags & XR_SPACE_VELOCITY_LINEAR_VALID_BIT) {
    t.head_flags |= 2;
    std::memcpy(t.head_linear_velocity, &head_vel.linearVelocity, 12);
    std::memcpy(t.head_angular_velocity, &head_vel.angularVelocity, 12);
  }
  if (state_ == XR_SESSION_STATE_FOCUSED && action_set_) {
    XrActiveActionSet aas[2] = {{action_set_, XR_NULL_PATH}, {gaze_set_, XR_NULL_PATH}};
    XrActionsSyncInfo si{XR_TYPE_ACTIONS_SYNC_INFO};
    si.countActiveActionSets = 1;
    if (gaze_set_ && (cfg_.tracking & nlp::kTrackGaze)) aas[si.countActiveActionSets++] = {gaze_set_, XR_NULL_PATH};
    si.activeActionSets = aas;
    xrSyncActions(session_, &si);
    for (int h = 0; h < 2; h++) {
      nlp::ControllerState& c = t.hand[h];
      XrActionStateGetInfo gi{XR_TYPE_ACTION_STATE_GET_INFO};
      gi.subactionPath = hand_path_[h];
      auto f = [&](XrAction a) {
        XrActionStateFloat s{XR_TYPE_ACTION_STATE_FLOAT};
        gi.action = a;
        xrGetActionStateFloat(session_, &gi, &s);
        return s.isActive ? s.currentState : 0.0f;
      };
      auto b = [&](XrAction a) {
        XrActionStateBoolean s{XR_TYPE_ACTION_STATE_BOOLEAN};
        gi.action = a;
        xrGetActionStateBoolean(session_, &gi, &s);
        return s.isActive && s.currentState;
      };
      XrActionStatePose ps{XR_TYPE_ACTION_STATE_POSE};
      gi.action = a_grip_pose_;
      xrGetActionStatePose(session_, &gi, &ps);
      if (ps.isActive) c.flags |= 1;
      c.trigger = f(a_trigger_);
      c.grip = f(a_squeeze_);
      XrActionStateVector2f vs{XR_TYPE_ACTION_STATE_VECTOR2F};
      gi.action = a_stick_;
      xrGetActionStateVector2f(session_, &gi, &vs);
      if (vs.isActive) { c.stick_x = vs.currentState.x; c.stick_y = vs.currentState.y; }
      if (b(a_btn_a_)) c.buttons |= nlp::kBtnA;
      if (b(a_btn_b_)) c.buttons |= nlp::kBtnB;
      if (b(a_menu_)) c.buttons |= nlp::kBtnMenu;
      if (b(a_stick_click_)) c.buttons |= nlp::kBtnStickClick;
      if (b(a_stick_touch_)) c.buttons |= nlp::kBtnStickTouch;
      if (b(a_trigger_touch_)) c.buttons |= nlp::kBtnTriggerTouch;
      if (b(a_btn_a_touch_)) c.buttons |= nlp::kBtnATouch;
      if (b(a_btn_b_touch_)) c.buttons |= nlp::kBtnBTouch;
      if (b(a_thumbrest_touch_)) c.buttons |= nlp::kBtnThumbrestTouch;
      if (c.trigger > 0.75f) c.buttons |= nlp::kBtnTriggerClick;
      if (c.grip > 0.75f) c.buttons |= nlp::kBtnGripClick;
      XrSpaceVelocity v{XR_TYPE_SPACE_VELOCITY};
      XrSpaceLocation l{XR_TYPE_SPACE_LOCATION, &v};
      if (XR_SUCCEEDED(xrLocateSpace(grip_space_[h], base_space_, display, &l)) &&
          (l.locationFlags & pose_ok) == pose_ok) {
        c.flags |= 2;
        PutPose(c.pose, l.pose);
        if (htc_) {
          if (hand_motion_[h].Update(display, l.pose, c.linear_velocity, c.angular_velocity)) c.flags |= 4;
        } else if (v.velocityFlags & XR_SPACE_VELOCITY_LINEAR_VALID_BIT) {
          c.flags |= 4;
          std::memcpy(c.linear_velocity, &v.linearVelocity, 12);
          std::memcpy(c.angular_velocity, &v.angularVelocity, 12);
        }
      }
      XrSpaceLocation la{XR_TYPE_SPACE_LOCATION};
      if (XR_SUCCEEDED(xrLocateSpace(aim_space_[h], base_space_, display, &la))) PutPose(c.aim, la.pose);
    }
    std::vector<nlp::Haptics> hs;
    {
      std::lock_guard<std::mutex> l(haptic_mu_);
      hs.swap(haptics_);
    }
    for (auto& hp : hs) {
      // The values come from the PC as SteamVR gives them; HTC's runtime aborts the app on some of them.
      if (hp.hand > 1 || !std::isfinite(hp.amplitude) || !std::isfinite(hp.duration_s) || !std::isfinite(hp.frequency))
        continue;
      static int logged = 0;
      if (logged < 20) {
        ++logged;
        LOGI("haptics: hand %d, amplitude %.3f, %.4f s, %.1f Hz", hp.hand, hp.amplitude, hp.duration_s, hp.frequency);
      }
      XrHapticVibration vib{XR_TYPE_HAPTIC_VIBRATION};
      vib.amplitude = std::clamp(hp.amplitude, 0.0f, 1.0f);
      if (vib.amplitude <= 0) continue;
      vib.duration = hp.duration_s > 0 ? XrDuration(std::min(hp.duration_s, 2.0f) * 1e9) : XR_MIN_HAPTIC_DURATION;
      vib.frequency = hp.frequency > 0 && hp.frequency <= 500 ? hp.frequency : XR_FREQUENCY_UNSPECIFIED;
      XrHapticActionInfo hi{XR_TYPE_HAPTIC_ACTION_INFO};
      hi.action = a_haptic_;
      hi.subactionPath = hand_path_[hp.hand];
      xrApplyHapticFeedback(session_, &hi, reinterpret_cast<XrHapticBaseHeader*>(&vib));
    }
  }
  return t;
}

// Starts the trackers the PC asks for. Where the whole home is in VR (VIVE), the hands too: they point in its menus.
void App::ConfigureTracking(uint32_t flags) { body_face_.Configure(flags | (VrHome() ? uint32_t(nlp::kTrackHands) : 0u)); }

// Bare hands in the menus of a VIVE, whose home is in VR: a tracked hand takes the place of a controller that is not in
// use, its pinch the trigger's. Returns the hands that did (bit 0 left, bit 1 right).
uint32_t App::HandsAsControllers(XrTime time, const XrPosef& head, nlp::Tracking* t) {
  nlp::Hands hands;
  if (!body_face_.ReadHands(base_space_, time, &hands)) return 0;
  uint32_t bare = 0, held = 0;
  for (int h = 0; h < 2; h++) {
    nlp::ControllerState& c = t->hand[h];
    if (!hands.flags[h] || (hands.joints[h][XR_HAND_JOINT_PALM_EXT].flags & 3) != 3) continue;
    if (c.flags & 1) { held |= 1u << h; continue; }   // the runtime still gives this controller
    XrVector3f joints[XR_HAND_JOINT_COUNT_EXT];
    for (int j = 0; j < XR_HAND_JOINT_COUNT_EXT; j++) joints[j] = GetPose(hands.joints[h][j].pose).position;
    const HandPointer p = PointWithHand(head, joints, h == 1);
    c = {};
    c.flags = 1 | 2;
    PutPose(c.pose, p.aim);
    PutPose(c.aim, p.aim);
    c.trigger = p.pinch;
    bare |= 1u << h;
  }
  static uint32_t logged = 0;
  if ((bare | held << 2) != logged) {
    logged = bare | held << 2;
    LOGI("menus: hands pointing 0x%x, hands tracked next to an active controller 0x%x", bare, held);
  }
  return bare;
}

// Puts the panel 2 m in front of the head, facing it, a little below eye level.
void App::PlacePanel(const XrPosef& head) {
  XrVector3f f = Rotate(head.orientation, {0, 0, -1});
  float n = std::sqrt(f.x * f.x + f.z * f.z);
  if (n < 0.1f) { f = {0, 0, -1}; n = 1; }   // looking straight up or down: face -z
  f = {f.x / n, 0, f.z / n};
  float yaw = std::atan2(-f.x, -f.z);
  panel_pose_.orientation = {0, std::sin(yaw / 2), 0, std::cos(yaw / 2)};
  panel_pose_.position = {head.position.x + 2.0f * f.x, head.position.y - 0.15f, head.position.z + 2.0f * f.z};
  // The floor grid starts under the feet, its lines along the gaze: the stage origin is wherever the boundary put it.
  grid_inv_.orientation = {0, -panel_pose_.orientation.y, 0, panel_pose_.orientation.w};
  XrVector3f o = Rotate(grid_inv_.orientation, {head.position.x, 0, head.position.z});
  grid_inv_.position = {-o.x, 0, -o.z};
}

// Shows the panel when no picture comes from the PC, or as a menu over the game (long press on the left menu
// button), moves the ray, handles clicks, and keeps the controllers' input away from the game while the menu is
// open. Returns whether the panel is shown.
bool App::UpdatePanel(nlp::Tracking& t, const XrSpaceLocation& head, bool streaming) {
  int64_t now = NowNs();
  // Left menu button: a long press opens the menu, a short one goes to the game (or closes the menu).
  nlp::ControllerState& left = t.hand[0];
  bool menu = left.buttons & nlp::kBtnMenu;
  left.buttons &= ~uint32_t(nlp::kBtnMenu);
  if (menu && !menu_was_) { menu_down_ns_ = now; menu_consumed_ = false; }
  if (menu && !menu_consumed_ && now - menu_down_ns_ > 600000000) {
    menu_consumed_ = true;
    if (streaming && !menu_open_) menu_open_ = true;
  }
  if (!menu && menu_was_ && !menu_consumed_) {
    if (menu_open_) menu_open_ = false;
    else if (streaming) menu_forward_until_ns_ = now + 100000000;   // replay the short press for the game
  }
  menu_was_ = menu;
  // Test hook: `setprop debug.newlink.menu <n>` opens the menu once per new n (as the long press does).
  {
    static int64_t last_menu_check_ns = 0;
    static char last_menu[PROP_VALUE_MAX] = "";
    static bool menu_primed = false;   // a value left from an earlier run does not open it
    if (now - last_menu_check_ns > 200000000) {
      last_menu_check_ns = now;
      char p[PROP_VALUE_MAX] = "";
      if (__system_property_get("debug.newlink.menu", p) > 0 && std::strcmp(p, last_menu) != 0) {
        std::strcpy(last_menu, p);
        if (menu_primed && streaming) menu_open_ = true;
      }
      menu_primed = true;
    }
  }
  if (!streaming || Desktop()) menu_open_ = false;   // the desktop has its bar instead
  if (!net_.connected() || !Desktop()) panel_.HideKeyboard();
  if (!menu_open_ && now < menu_forward_until_ns_) left.buttons |= nlp::kBtnMenu;

  bool shown = panel_ok_ && (!streaming || menu_open_);
  if (shown && !panel_shown_) PlacePanel(head.pose);
  panel_shown_ = shown;
  ray_hit_ = false;
  if (!shown) return false;

  // Ray of the hand that last pressed its trigger.
  bool click = UpdateTriggers(t);
  float u = -1, v = -1;
  float test_u = -1, test_v = -1;
  TestClick(&test_u, &test_v);
  const nlp::ControllerState& c = t.hand[ray_hand_];
  if (c.flags & 2) {
    float dist = 1.5f;
    if (!RayHit(c, panel_pose_, Panel::kMetersWide, Panel::kMetersHigh, &u, &v, &dist)) dist = 1.5f;
    SetRay(c, dist);
  }

  PanelModel m;
  m.ctl = control_.Get();
  // The PC answered the desktop request: its streamer connects to the stream, which opens now (not before, or a
  // running SteamVR could take it first).
  if (desktop_asked_ && m.ctl.launch_target == nlc::kDesktop && m.ctl.launch_result >= 0) {
    desktop_asked_ = false;
    if (m.ctl.launch_result == nlc::kStarted || m.ctl.launch_result == nlc::kAlreadyRunning) StartStream();
  }
  m.stream_on = stream_on_;
  m.vr_activity = true;
  m.vr_home = VrHome();
  m.desktop = Desktop() && streaming;
  {
    std::lock_guard<std::mutex> l(desktop_mu_);
    m.desktop_screen = int(desktop_info_.screen);
    m.desktop_screens = int(desktop_info_.screen_count);
  }
  m.desktop_size = menu_settings_.desktop_size;
  m.streaming = streaming;
  m.menu_open = menu_open_;
  m.library_settings = library_settings_;
  m.library_page = library_page_;
  m.eye_width = fovea_.on() ? fovea_.full : int(cfg_.width);
  m.fps = refresh_hz_;
  m.mbps = stat_mbps_;
  m.decode_ms = stat_decode_ms_;
  m.sharpen = menu_settings_.sharpen;
  m.pc_sharpen = int(pc_sharpen_);
  m.sharpen_by_runtime = RuntimeSharpens();   // our sharpening does not run: its row is greyed, on "Off"
  m.color = menu_settings_.color;
  m.pc_color = int(cfg_.color_mode <= 2 ? cfg_.color_mode : 0);
  m.volume = menu_settings_.volume;
  m.mic = menu_settings_.mic;
  m.mic_used = (audio_state_ & nlp::kMicToPc) != 0;
  m.dimming_available = xr_.local_dimming;
  m.dimming = menu_settings_.dimming;
  m.features = caps_.features;
  m.settings = menu_settings_;
  if (test_u >= 0) {   // hover first so the click lands on the button under that point
    panel_.Update(m, test_u, test_v, false);
    u = test_u;
    v = test_v;
    click = true;
  }
  PanelAction a = panel_.Update(m, u, v, click);
  FollowUpdate(env_, app_->activity->clazz, m.ctl, a.kind == PanelAction::kUpdate);
  // SteamVR closed on the PC (which keeps saying it runs while NewLink restarts it): back to the home by itself, after
  // 2 s in case it was only a moment. One closed before this view opened does not count.
  if (!a.kind && !streaming && !net_.connected() && m.ctl.steamvr_closed_ns > opened_ns_ &&
      now - m.ctl.steamvr_closed_ns > 2000000000 && (m.ctl.launch_target == 0 || m.ctl.launch_target == nlc::kSteamVr)) {
    LOGI("SteamVR closed on the PC: back to the home");
    opened_ns_ = now;   // once
    a.kind = PanelAction::kBackHome;
  }
  switch (a.kind) {
    case PanelAction::kChoose: control_.Choose(a.pc); break;
    case PanelAction::kShowList: control_.ShowList(); break;
    case PanelAction::kLinkMode: control_.SetLinkMode(a.value); break;
    case PanelAction::kCallAddress: control_.CallAddress(a.text); break;
    case PanelAction::kLaunchSteamVr:
      // Starts SteamVR if it is not open yet (an open one: the PC stops the Library's runtime server, which would
      // hold the stream); either way its picture is now welcome.
      control_.Launch(nlc::kSteamVr);
      StartStream();
      break;
    case PanelAction::kLaunchDesktop: control_.Launch(nlc::kDesktop); desktop_asked_ = true; break;
    case PanelAction::kLaunchLibrary:   // the PC starts its runtime server, which connects to the stream
      control_.Launch(nlc::kLibrary);
      StartStream();
      break;
    case PanelAction::kLaunchGame: control_.LaunchGame(uint32_t(a.value)); break;
    case PanelAction::kQuitGame: control_.QuitGame(); menu_open_ = false; break;
    case PanelAction::kLibrarySettings: library_settings_ = true; break;
    case PanelAction::kLibraryBack: library_settings_ = false; break;
    case PanelAction::kLibraryPage: library_page_ = std::max(0, a.value); break;
    case PanelAction::kRenderSize: case PanelAction::kLibBitrate: case PanelAction::kLibAudio: {
      nlc::LibrarySettings s = m.ctl.lib_settings;
      if (a.kind == PanelAction::kRenderSize) s.eye_size = uint32_t(a.value);
      else if (a.kind == PanelAction::kLibBitrate) s.mbps = uint32_t(a.value);
      else s.audio = uint32_t(a.value);
      control_.SetLibrarySettings(s);
      break;
    }
    case PanelAction::kResume: menu_open_ = false; break;
    case PanelAction::kRecenter: recenter_flip_ = !recenter_flip_; menu_open_ = false; break;
    case PanelAction::kSharpen: menu_settings_.sharpen = a.value; SaveMenuSettings(); break;
    case PanelAction::kColor: menu_settings_.color = a.value; SaveMenuSettings(); break;
    case PanelAction::kVolume: menu_settings_.volume = a.value; SaveMenuSettings(); SendAudioSettings(true); break;
    case PanelAction::kMic: menu_settings_.mic = a.value != 0; SaveMenuSettings(); SendAudioSettings(true); break;
    case PanelAction::kDimming: menu_settings_.dimming = a.value != 0; SaveMenuSettings(); break;
    case PanelAction::kSetting: menu_settings_.*a.setting = a.value; SaveMenuSettings(); break;
    case PanelAction::kBackHome:
      if (VrHome()) { StopStream(); control_.ClearLaunch(); menu_open_ = false; }   // the home is here
      else ANativeActivity_finish(app_->activity);
      break;
    default: break;
  }
  if (streaming) {   // the menu is open: the game gets no input meanwhile
    for (auto& h : t.hand) { h.buttons = 0; h.trigger = h.grip = h.stick_x = h.stick_y = 0; }
  }
  return true;
}

bool App::UpdateTriggers(const nlp::Tracking& t) {
  bool click = false;
  for (int h = 0; h < 2; h++) {
    float tr = t.hand[h].trigger;
    bool down = trigger_down_[h] ? tr > 0.55f : tr > 0.75f;
    if (down && !trigger_down_[h]) {
      if (h == ray_hand_) click = true;
      else left_held_back_ = true;   // this press only moves the ray to that hand
      ray_hand_ = h;
    }
    trigger_down_[h] = down;
  }
  if (!trigger_down_[ray_hand_]) left_held_back_ = false;
  return click;
}

bool App::RayHit(const nlp::ControllerState& c, const XrPosef& quad, float w, float h, float* u, float* v, float* dist) {
  if (!(c.flags & 2)) return false;
  XrPosef aim = GetPose(c.aim);
  XrVector3f d = Rotate(aim.orientation, {0, 0, -1});
  XrQuaternionf inv{-quad.orientation.x, -quad.orientation.y, -quad.orientation.z, quad.orientation.w};
  XrVector3f o = Rotate(inv, {aim.position.x - quad.position.x, aim.position.y - quad.position.y,
                              aim.position.z - quad.position.z});
  XrVector3f ld = Rotate(inv, d);
  if (!(ld.z < -1e-4f && o.z > 0)) return false;
  float k = -o.z / ld.z;
  float pu = (o.x + k * ld.x) / w + 0.5f, pv = 0.5f - (o.y + k * ld.y) / h;
  if (pu < 0 || pu > 1 || pv < 0 || pv > 1) return false;
  *u = pu;
  *v = pv;
  *dist = k;
  return true;
}

void App::SetRay(const nlp::ControllerState& c, float dist) {
  XrPosef aim = GetPose(c.aim);
  XrVector3f d = Rotate(aim.orientation, {0, 0, -1});
  ray_hit_ = true;
  ray_from_ = aim.position;
  ray_to_ = {aim.position.x + d.x * dist, aim.position.y + d.y * dist, aim.position.z + d.z * dist};
}

// The virtual screen: in front of the user at eye height, facing them, upright.
void App::PlaceDesktop(const XrPosef& head) {
  XrVector3f f = Rotate(head.orientation, {0, 0, -1});
  float n = std::sqrt(f.x * f.x + f.z * f.z);
  if (n < 0.1f) { f = {0, 0, -1}; n = 1; }
  f = {f.x / n, 0, f.z / n};
  float yaw = std::atan2(-f.x, -f.z);
  desktop_pose_.orientation = {0, std::sin(yaw / 2), 0, std::cos(yaw / 2)};
  desktop_pose_.position = {head.position.x + 2.0f * f.x, head.position.y, head.position.z + 2.0f * f.z};
  desktop_placed_ = true;
}

// Test hook: `setprop debug.newlink.click <n>:<x>:<y>` clicks at panel pixel (x, y) once per new n (the panel, or
// the desktop's bar in the VR view: its strip is the panel's bottom 72 pixels).
bool App::TestClick(float* u, float* v) {
  static char last_click[PROP_VALUE_MAX] = "";
  static int64_t last_click_check_ns = 0;
  static bool primed = false;   // a value left from an earlier run does not click
  const int64_t now = NowNs();
  if (now - last_click_check_ns < 200000000) return false;
  last_click_check_ns = now;
  char p[PROP_VALUE_MAX] = "";
  int n = 0, x = 0, y = 0;
  bool hit = false;
  if (__system_property_get("debug.newlink.click", p) > 0 && std::strcmp(p, last_click) != 0) {
    std::strcpy(last_click, p);
    if (primed && std::sscanf(p, "%d:%d:%d", &n, &x, &y) == 3) {
      *u = float(x) / Panel::kWidth;
      *v = float(y) / Panel::kHeight;
      LOGI("test click at %d,%d", x, y);
      hit = true;
    }
  }
  primed = true;
  return hit;
}

// "Big screen": the bar under the virtual screen, the window's own (panel.cpp, painted alone in the panel's bottom
// strip): the PC's screens, the screen's width, back to the window, leave the desktop.
bool App::UpdateDesktopBar(nlp::Tracking& t) {
  auto place = [&] {
    bar_pose_ = desktop_pose_;
    bar_pose_.position.y -= DesktopSize().height / 2 + 0.04f + BarHigh() / 2;
  };
  place();
  const nlp::ControllerState& c = t.hand[ray_hand_];
  float u = -1, v = -1, dist = 0;
  const bool on = RayHit(c, bar_pose_, Panel::kMetersWide, BarHigh(), &u, &v, &dist);
  bool click = false;
  if (on) {
    click = UpdateTriggers(t);
    SetRay(c, dist);
    if (pointer_sent_.buttons) {   // dragged here from the screen: the PC's mouse lets go
      pointer_sent_ = nlp::Pointer{-1, -1, 0, 0, 0};
      net_.Send(nlp::kPointer, &pointer_sent_, sizeof pointer_sent_);
      left_held_back_ = true;
    }
    if (click) left_held_back_ = true;   // a press that slides off to the screen does not click there
  }
  PanelModel m;
  m.ctl = control_.Get();
  m.window = m.vr_activity = m.streaming = m.desktop = true;
  {
    std::lock_guard<std::mutex> l(desktop_mu_);
    m.desktop_screen = int(desktop_info_.screen);
    m.desktop_screens = int(desktop_info_.screen_count);
  }
  m.desktop_size = menu_settings_.desktop_size;
  float pu = on ? u : -1, pv = on ? 1 - (1 - v) * float(panel_.DesktopStrip()) / Panel::kHeight : -1;
  if (TestClick(&pu, &pv)) {   // hover first so the click lands on the button under that point
    panel_.Update(m, pu, pv, false);
    click = true;
  }
  const PanelAction a = panel_.Update(m, pu, pv, click);
  place();   // the keyboard was shown or hidden
  switch (a.kind) {
    case PanelAction::kKey: net_.Send(nlp::kKeyPress, &a.key, sizeof a.key); break;
    case PanelAction::kSelectScreen: {
      nlp::DesktopCommand dc{nlp::kDesktopSelectScreen, uint32_t(a.screen)};
      net_.Send(nlp::kDesktopCommand, &dc, sizeof dc);
      break;
    }
    case PanelAction::kScreenSize: menu_settings_.desktop_size = a.value; SaveMenuSettings(); break;
    case PanelAction::kBigScreen:   // back to the window, which takes the stream again (the PC's streamer waits)
      if (VrHome()) {   // no window: leaving the big screen leaves the desktop
        nlp::DesktopCommand dc{nlp::kDesktopQuit};
        net_.Send(nlp::kDesktopCommand, &dc, sizeof dc);
        StopStream();
        control_.ClearLaunch();
        break;
      }
      StopStream();
      DesktopBackToWindow() = true;
      ANativeActivity_finish(app_->activity);
      break;
    case PanelAction::kQuitDesktop: {
      nlp::DesktopCommand dc{nlp::kDesktopQuit};
      net_.Send(nlp::kDesktopCommand, &dc, sizeof dc);
      StopStream();
      if (VrHome()) control_.ClearLaunch();
      else ANativeActivity_finish(app_->activity);   // back to the window's home screen
      break;
    }
    default: break;
  }
  return on;
}

// The ray of the controller that last pressed its trigger is the PC's mouse: where it meets the virtual screen, the
// trigger (left button), the grip (right button), the stick click (middle button) and the stick (wheel).
void App::UpdateDesktopPointer(const nlp::Tracking& t, float dt) {
  UpdateTriggers(t);
  const nlp::ControllerState& c = t.hand[ray_hand_];
  const XrExtent2Df size = DesktopSize();
  nlp::Pointer p{-1, -1, 0, 0, 0};
  float dist = 0;
  if (RayHit(c, desktop_pose_, size.width, size.height, &p.u, &p.v, &dist)) SetRay(c, dist);
  else if (c.flags & 2) SetRay(c, 2.5f);
  if (trigger_down_[ray_hand_] && !left_held_back_) p.buttons |= nlp::kPointerLeft;
  if (c.grip > 0.75f) p.buttons |= nlp::kPointerRight;
  if (c.buttons & nlp::kBtnStickClick) p.buttons |= nlp::kPointerMiddle;
  // Stick: up to about 12 notches a second, past a dead zone; the larger axis only.
  auto speed = [](float x) { float a = std::fabs(x); return a < 0.25f ? 0.0f : (x > 0 ? 1.0f : -1.0f) * (a - 0.25f) / 0.75f; };
  const bool vertical = std::fabs(c.stick_y) >= std::fabs(c.stick_x);
  wheel_acc_ += vertical ? speed(c.stick_y) * 1440.0f * dt : 0;
  hwheel_acc_ += vertical ? 0 : speed(c.stick_x) * 1440.0f * dt;
  if (!speed(c.stick_y)) wheel_acc_ = 0;
  if (!speed(c.stick_x)) hwheel_acc_ = 0;
  p.wheel = int32_t(wheel_acc_);
  p.hwheel = int32_t(hwheel_acc_);
  wheel_acc_ -= float(p.wheel);
  hwheel_acc_ -= float(p.hwheel);
  // Sent when something changed: a move of a tenth of a pixel or more on a 2560 px screen, a button, the wheel.
  const bool moved = std::fabs(p.u - pointer_sent_.u) > 0.00004f || std::fabs(p.v - pointer_sent_.v) > 0.00004f;
  if (moved || p.buttons != pointer_sent_.buttons || p.wheel || p.hwheel) {
    net_.Send(nlp::kPointer, &p, sizeof p);
    pointer_sent_ = p;
  }
}

// Copies the PC's screen into the virtual screen's swapchain (natural colours, no sharpening: text stays as is).
void App::DrawDesktop() {
  uint32_t idx = 0;
  XrSwapchainImageAcquireInfo ai{XR_TYPE_SWAPCHAIN_IMAGE_ACQUIRE_INFO};
  xrAcquireSwapchainImage(desktop_sc_.handle, &ai, &idx);
  XrSwapchainImageWaitInfo wi{XR_TYPE_SWAPCHAIN_IMAGE_WAIT_INFO};
  wi.timeout = XR_INFINITE_DURATION;
  xrWaitSwapchainImage(desktop_sc_.handle, &wi);
  glBindFramebuffer(GL_FRAMEBUFFER, desktop_sc_.fbos[idx]);
  glViewport(0, 0, desktop_sc_.width, desktop_sc_.height);
  glDisable(GL_BLEND);
  glUseProgram(program_);
  glActiveTexture(GL_TEXTURE0);
  glBindTexture(GL_TEXTURE_EXTERNAL_OES, video_[0].texture);
  glUniform1i(glGetUniformLocation(program_, "tex"), 0);
  glUniform2f(glGetUniformLocation(program_, "texel"), 1.0f / float(desktop_sc_.width), 1.0f / float(desktop_sc_.height));
  glUniform1f(glGetUniformLocation(program_, "sharp"), 0.0f);
  glUniform4f(glGetUniformLocation(program_, "warp"), 0, 0, 0, 1);
  glUniform3f(glGetUniformLocation(program_, "fovea"), 0.5f, 0.5f, 1);
  glUniform1f(glGetUniformLocation(program_, "oval"), 0.0f);
  glUniform4f(glGetUniformLocation(program_, "part"), 0, 0, 0, 0);
  glUniform4f(glGetUniformLocation(program_, "area"), 0, 0, 1, 1);
  glUniform2fv(glGetUniformLocation(program_, "used"), 1, video_[0].used);
  glUniform1i(glGetUniformLocation(program_, "moves"), 1);   // on the video's unit, left there, the draw is refused: black screen
  glUniform1f(glGetUniformLocation(program_, "ahead"), 0.0f);
  glUniform1i(glGetUniformLocation(program_, "color_mode"), 0);
  glUniform1f(glGetUniformLocation(program_, "saturation"), 1.0f);
  glUniform1i(glGetUniformLocation(program_, "grid"), 0);
  glBindVertexArray(vao_);
  glDrawArrays(GL_TRIANGLES, 0, 3);
  // The PC's own mouse pointer is not in the captured picture: a small dot shows where the ray points, a dark
  // outline around a light centre so that it shows on any background. The framebuffer's rows go bottom-up.
  const nlp::Pointer& p = pointer_sent_;
  if (p.u >= 0 && p.v >= 0) {
    const int r = std::max(4, desktop_sc_.width / 320);
    const int x = int(p.u * float(desktop_sc_.width)), y = int((1 - p.v) * float(desktop_sc_.height));
    glEnable(GL_SCISSOR_TEST);
    glScissor(x - r - 2, y - r - 2, 2 * r + 4, 2 * r + 4);
    glClearColor(0.02f, 0.02f, 0.05f, 1);
    glClear(GL_COLOR_BUFFER_BIT);
    glScissor(x - r, y - r, 2 * r, 2 * r);
    glClearColor(p.buttons ? 0.45f : 1.0f, p.buttons ? 0.55f : 1.0f, 1.0f, 1);
    glClear(GL_COLOR_BUFFER_BIT);
    glDisable(GL_SCISSOR_TEST);
  }
  glBindFramebuffer(GL_FRAMEBUFFER, 0);
  XrSwapchainImageReleaseInfo ri{XR_TYPE_SWAPCHAIN_IMAGE_RELEASE_INFO};
  xrReleaseSwapchainImage(desktop_sc_.handle, &ri);
}

void App::StartStream() {
  if (stream_on_) return;
  stream_on_ = true;
  net_.Start(device_name_, [this](uint8_t t, const uint8_t* d, size_t n) { OnMessage(t, d, n); },
             [this](bool connected) {
               if (connected) {
                 resend_info_ = true;
               } else {
                 video_ready_ = false;
                 space_warp_asked_ = false;   // the next PC may not know it
                 want_audio_ = 0;  // the microphone stops at the next audio update (within a second)
               }
             });
  LOGI("stream: waiting for the PC on TCP %d", nlp::kTcpPort);
}

void App::StopStream() {
  if (!stream_on_) return;
  stream_on_ = false;
  net_.Stop();
  video_ready_ = false;
  want_audio_ = 0;
  {
    // The decoders (two real-time threads each) do not run behind the home or with no PC.
    std::lock_guard<std::mutex> l(dec_mu_);
    ReapRetired(true);
    for (int e = 0; e < 2; e++) {
      ReleaseVideo(e);
      decoders_[e].Stop();
    }
  }
  {
    std::lock_guard<std::mutex> l(cfg_mu_);
    cfg_pending_ = false;
  }
  cfg_.mode = nlp::kModeVr;
  ConfigureTracking(0);   // the hands still point in a VIVE's home
  LOGI("stream: closed, back to the home screen");
}

void App::StopAudio() {
  std::lock_guard<std::mutex> l(audio_mu_);
  if (audio_state_ & nlp::kAudioToHeadset) audio_out_.Stop();
  if (audio_state_ & nlp::kMicToPc) mic_.Stop();
  audio_state_ = 0;
}

// Starts or stops the PC sound and the microphone as the PC asks (render thread, once per second). The
// microphone only runs while a PC is connected and asks for it.
void App::UpdateAudio() {
  wifi_lock_.Hold(env_, app_->activity->clazz, net_.connected());
  uint32_t want = net_.connected() ? want_audio_.load() : 0;
  std::lock_guard<std::mutex> l(audio_mu_);
  if ((want & nlp::kAudioToHeadset) && !(audio_state_ & nlp::kAudioToHeadset)) {
    if (audio_out_.Start()) {
      audio_state_ |= nlp::kAudioToHeadset;
      audio_out_.dropped_frames = 0;   // what arrived while it was off is not a loss
    }
  } else if (!(want & nlp::kAudioToHeadset) && (audio_state_ & nlp::kAudioToHeadset)) {
    audio_out_.Stop();
    audio_state_ &= ~uint32_t(nlp::kAudioToHeadset);
  }
  constexpr uint32_t kMicMode = nlp::kMicNoNoiseSuppression;
  if ((audio_state_ & nlp::kMicToPc) && (want & nlp::kMicToPc) && ((want ^ audio_state_) & kMicMode)) {
    mic_.Stop();  // the PC changed the microphone processing: reopen
    audio_state_ &= ~uint32_t(nlp::kMicToPc);
  }
  if ((audio_state_ & nlp::kMicToPc) && mic_.lost()) {   // its device went away: reopened just below
    mic_.Stop();
    audio_state_ &= ~uint32_t(nlp::kMicToPc);
  }
  if ((want & nlp::kMicToPc) && !(audio_state_ & nlp::kMicToPc)) {
    if (!HasMicPermission(env_, app_->activity->clazz)) {
      if (!mic_permission_asked_) {
        LOGI("microphone permission not granted");  // asked at start (Init); the PC sees no microphone
        mic_permission_asked_ = true;
      }
    } else if (StartMicToPc(mic_, net_, &mic_seq_, &mic_muted_, !(want & kMicMode))) {
      audio_state_ = (audio_state_ & ~kMicMode) | nlp::kMicToPc | (want & kMicMode);
    }
  } else if (!(want & nlp::kMicToPc) && (audio_state_ & nlp::kMicToPc)) {
    mic_.Stop();
    audio_state_ &= ~uint32_t(nlp::kMicToPc);
    LOGI("microphone stopped");
  }
}

// The standard extension where the runtime has it, else PICO's battery input. A controller that sleeps or gives way to a
// bare hand keeps its last level.
void App::ReadControllerBatteries() {
  for (int h = 0; h < 2; h++) {
    ControllerBattery now = controller_battery_[h];
    XrBatteryStateDisplayEXT level{XR_TYPE_BATTERY_STATE_DISPLAY_EXT};
    XrInteractionProfileState profile{XR_TYPE_INTERACTION_PROFILE_STATE, &level};
    XrActionStateGetInfo gi{XR_TYPE_ACTION_STATE_GET_INFO, nullptr, a_battery_, hand_path_[h]};
    XrActionStateFloat input{XR_TYPE_ACTION_STATE_FLOAT};
    if (xr_.battery_state) {
      if (XR_SUCCEEDED(xrGetCurrentInteractionProfile(session_, hand_path_[h], &profile)) &&
          (level.stateFlags & XR_BATTERY_STATE_DISPLAY_STATE_VALID_BIT_EXT) &&
          !(level.stateFlags & XR_BATTERY_STATE_DISPLAY_STATE_NO_BATTERY_BIT_EXT))
        now = {int(std::lround(std::clamp(level.batteryLevel, 0.0f, 1.0f) * 100)),
               (level.stateFlags & XR_BATTERY_STATE_DISPLAY_STATE_CHARGING_BIT_EXT) ? 1 : 0};
    } else if (a_battery_ && XR_SUCCEEDED(xrGetActionStateFloat(session_, &gi, &input)) && input.isActive &&
               nlv::PicoBatteryPercent(input.currentState) >= 0) {
      now.percent = nlv::PicoBatteryPercent(input.currentState);
    }
    if (now.percent != controller_battery_[h].percent)
      LOGI("%s controller battery: %d%% (raw %.2f)", h ? "right" : "left", now.percent, input.currentState);
    controller_battery_[h] = now;
  }
}

void App::SendStats() {
  int64_t now = NowNs();
  if (now - last_stats_ns_ < 1000000000) return;
  double secs = last_stats_ns_ ? double(now - last_stats_ns_) / 1e9 : 1.0;
  last_stats_ns_ = now;
  uint32_t dec = decoders_[0].decoded + decoders_[1].decoded;
  uint64_t dns = decoders_[0].decode_ns_sum + decoders_[1].decode_ns_sum;
  uint64_t bytes = net_.bytes_received;
  nlp::Stats s{};
  s.frames_received = frames_received_.exchange(0);
  s.frames_decoded = dec - last_decoded_;
  s.frames_shown = frames_shown_;
  uint32_t dec_left = decoders_[0].decoded;
  uint32_t left = dec_left - last_decoded_left_;
  last_decoded_left_ = dec_left;
  s.frames_replaced = left > frames_shown_ ? left - frames_shown_ : 0;
  s.slack_min_ms = slack_n_ ? float(slack_min_) : 0;
  s.slack_avg_ms = slack_n_ ? float(slack_sum_ / slack_n_) : 0;
  if (!slacks_.empty()) {
    std::sort(slacks_.begin(), slacks_.end());
    s.slack_p05_ms = slacks_[slacks_.size() * 5 / 100];
    s.slack_p95_ms = slacks_[slacks_.size() * 95 / 100];
  }
  const float display_ms = slack_n_ ? float(display_sum_ms_ / slack_n_) : 0;
  display_sum_ms_ = 0;
  slacks_.clear();
  slack_sum_ = 0;
  slack_min_ = 1e9;
  slack_n_ = 0;
  s.decode_ms = s.frames_decoded ? float(double(dns - last_decode_ns_) / 1e6 / s.frames_decoded) : 0;
  s.network_kbps = float(double(bytes - last_bytes_) * 8 / 1000 / secs);
  s.loop_hz = float(loops_ / secs);
  loops_ = 0;
  last_decoded_ = dec;
  last_decode_ns_ = dns;
  last_bytes_ = bytes;
  frames_shown_ = 0;
  stat_mbps_ = s.network_kbps / 1000;
  if (s.frames_decoded) stat_decode_ms_ = s.decode_ms;
  AddPerformance(s, float(secs), display_ms);
  {
    // To the PC app (control channel), whether or not the stream runs: NewLink and the VR Performance Logger use it.
    DeviceState d = device_.Get();
    nlc::Telemetry t{};
    t.version = 1;
    t.battery_pct = int8_t(d.battery_pct);
    t.charging = int8_t(d.charging);
    t.battery_temp_dc = int16_t(d.battery_temp_dc);
    t.thermal_status = int8_t(d.thermal_status);
    t.streaming = s.frames_received > 0 ? 1 : 0;
    t.wifi_mhz = uint32_t(d.wifi_mhz);
    t.wifi_rssi_dbm = d.wifi_rssi_dbm;
    t.wifi_tx_mbps = uint32_t(d.wifi_tx_mbps);
    t.wifi_rx_mbps = uint32_t(d.wifi_rx_mbps);
    t.display_hz = display_hz_;
    t.fps_shown = float(s.frames_shown / secs);
    t.decode_ms = s.decode_ms;
    t.network_mbps = s.network_kbps / 1000;
    t.slack_p05_ms = s.slack_p05_ms;
    t.frames_received = s.frames_received;
    t.frames_replaced = s.frames_replaced;
    control_.SendTelemetry(t, true);
  }
  ReadControllerBatteries();
  if (net_.connected()) {
    net_.Send(nlp::kStats, &s, sizeof s);
    const DeviceState d = device_.Get();
    nlp::Battery battery{{int8_t(d.battery_pct), -1, -1}, {int8_t(d.charging), -1, -1}};
    for (int h = 0; h < 2; h++) {
      battery.percent[h + 1] = int8_t(controller_battery_[h].percent);
      battery.charging[h + 1] = int8_t(controller_battery_[h].charging);
    }
    net_.Send(nlp::kBattery, &battery, sizeof battery);
    if (s.frames_received)
      LOGI("stats: received %u, decoded %u, shown %u, replaced %u, decode %.2f ms, slack min %.2f p05 %.2f avg %.2f "
           "p95 %.2f ms, %.1f Mb/s", s.frames_received, s.frames_decoded, s.frames_shown, s.frames_replaced, s.decode_ms,
           s.slack_min_ms, s.slack_p05_ms, s.slack_avg_ms, s.slack_p95_ms, s.network_kbps / 1000);
    if (s.frames_received)
      LOGI("pacing: %u display frames without a new picture, %u skipped, %u decoded < 4 ms after the previous, %u > 18 ms, "
           "jitter buffer %u; dropped at input %u+%u, longest input wait %.1f ms, pose missing %u, largest frame %u kB, "
           "key frames asked %u, waits for the other eye %u", empty_, decoders_[0].skipped.exchange(0), decoders_[0].bunched.exchange(0),
           decoders_[0].gaps.exchange(0), keep_frames_, decoders_[0].dropped.exchange(0), decoders_[1].dropped.exchange(0),
           std::max(decoders_[0].wait_ns_max.exchange(0), decoders_[1].wait_ns_max.exchange(0)) / 1e6,
           decoders_[0].pose_missing.exchange(0) + decoders_[1].pose_missing.exchange(0),
           std::max(decoders_[0].max_au.exchange(0), decoders_[1].max_au.exchange(0)) / 1000, key_asked_.exchange(0),
           eye_wait_);
    if (warp_frames_)
      LOGI("space warp: %u frames %s (%u of the same picture) in %.1f s, display %.0f Hz, app loop %.0f Hz",
           warp_frames_, space_warp_.own() ? "made by NewLink" : "sent to the runtime", warp_repeats_, secs, display_hz_, s.loop_hz);
    if (eye_gaps_ && picks_)
      LOGI("eyes: %.1f ms apart when received, %.1f ms when decoded; picture picked %.1f ms into the display frame",
           eye_in_gap_ns_ / 1e6 / eye_gaps_, eye_out_gap_ns_ / 1e6 / eye_gaps_, pick_ns_ / 1e6 / picks_);
    eye_in_gap_ns_ = eye_out_gap_ns_ = pick_ns_ = 0;
    eye_gaps_ = picks_ = 0;
    LOGI("tracking: %u frames position not tracked, %u orientation not tracked, largest head move between frames %.1f mm, "
         "%.2f deg, latency %.1f ms, predicted %.1f ms ahead, picture vs head when shown up to %.1f mm %.2f deg",
         head_untracked_, head_rot_untracked_, head_jump_mm_, head_turn_deg_, latency_ns_ / 1e6, horizon_ns_ / 1e6,
         miss_mm_, miss_deg_);
    miss_mm_ = miss_deg_ = head_turn_deg_ = 0;
    head_untracked_ = head_rot_untracked_ = 0;
    head_jump_mm_ = 0;
    empty_ = 0;
    eye_wait_ = 0;
    warp_frames_ = warp_repeats_ = 0;
    if (audio_state_ & nlp::kAudioToHeadset)
      LOGI("audio: buffered %d ms, underruns %u, dropped %u frames, peak %d of 32767%s, microphone %s",
           audio_out_.buffered_ms(), audio_out_.underruns.exchange(0), audio_out_.dropped_frames.exchange(0),
           audio_out_.peak.load(), audio_out_.peak.exchange(0) == 0 ? " (silence from the PC)" : "",
           mic_.running() ? "on" : "off");
  }
}

void App::PollXrEvents() {
  XrEventDataBuffer ev{XR_TYPE_EVENT_DATA_BUFFER};
  while (xrPollEvent(instance_, &ev) == XR_SUCCESS) {
    if (ev.type == XR_TYPE_EVENT_DATA_SESSION_STATE_CHANGED) {
      auto* sc = reinterpret_cast<XrEventDataSessionStateChanged*>(&ev);
      state_ = sc->state;
      if (state_ == XR_SESSION_STATE_FOCUSED && remake_hands_) {   // back from the permission's dialog
        remake_hands_ = false;
        body_face_.RemakeHands();
      }
      LOGI("session state %d", int(state_));
      if (state_ == XR_SESSION_STATE_READY) {
        menu_settings_.Load(menu_settings_path_);   // the window may have changed them meanwhile
        ApplyMenuSettings();
        XrSessionBeginInfo bi{XR_TYPE_SESSION_BEGIN_INFO};
        bi.primaryViewConfigurationType = XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO;
        session_running_ = XrOk(xrBeginSession(session_, &bi), "xrBeginSession");
        ConfigureTracking(0);   // the hands again; the stream asks for its own trackers when it is back
        // Back in VR (the app was left for the PICO home, then picked again): the PC's picture and sound are welcome.
        if (session_running_ && stream_paused_) {
          stream_paused_ = false;
          StartStream();
        }
        // CPU and GPU at their sustained high level: the runtime otherwise lowers the clocks for a light app like
        // this one, and the network and decoder threads fall behind when the tracking services need more.
        PFN_xrPerfSettingsSetPerformanceLevelEXT set_level = nullptr;
        if (xr_.perf_settings &&
            XR_SUCCEEDED(xrGetInstanceProcAddr(instance_, "xrPerfSettingsSetPerformanceLevelEXT",
                                               reinterpret_cast<PFN_xrVoidFunction*>(&set_level))) && set_level) {
          XrResult c = set_level(session_, XR_PERF_SETTINGS_DOMAIN_CPU_EXT, XR_PERF_SETTINGS_LEVEL_SUSTAINED_HIGH_EXT);
          XrResult g = set_level(session_, XR_PERF_SETTINGS_DOMAIN_GPU_EXT, XR_PERF_SETTINGS_LEVEL_SUSTAINED_HIGH_EXT);
          LOGI("performance level sustained high: cpu %d, gpu %d", int(c), int(g));
        }
      } else if (state_ == XR_SESSION_STATE_STOPPING) {
        passthrough_.HideBoundary(false, NowNs());
        passthrough_.Show(false);
        xrEndSession(session_);
        session_running_ = false;
        // Left for the PICO home (the app keeps running behind it): the stream closes, so the PC's sound stops
        // too, until the session runs again.
        if (stream_on_) {
          StopStream();
          StopAudio();
          stream_paused_ = true;
        }
        body_face_.Configure(0);   // the trackers stop with the session
      } else if (state_ == XR_SESSION_STATE_EXITING || state_ == XR_SESSION_STATE_LOSS_PENDING) {
        quit_ = true;
      }
    } else if (ev.type == XR_TYPE_EVENT_DATA_REFERENCE_SPACE_CHANGE_PENDING) {
      recentre_at_ = reinterpret_cast<XrEventDataReferenceSpaceChangePending*>(&ev)->changeTime;
      LOGI("the headset was recentred");
    } else if (ev.type == XR_TYPE_EVENT_DATA_INSTANCE_LOSS_PENDING) {
      quit_ = true;
    } else {
      passthrough_.OnEvent(ev);
    }
    ev = {XR_TYPE_EVENT_DATA_BUFFER};
  }
}

void App::Frame() {
  ApplyPendingConfig();
  if (pc_audio_pending_.exchange(false)) {
    menu_settings_.volume = std::clamp(pc_audio_volume_.load(), 0, 100);
    menu_settings_.mic = pc_audio_mic_;
    SaveMenuSettings();   // the menu shows it the next time it is drawn
  }
  if ((body_face_.wants_meta_body() || body_face_.wide_hands()) && !body_permission_asked_) {
    body_permission_asked_ = true;
    remake_hands_ = !HasPermission(env_, app_->activity->clazz, kMetaBodyPermission);
    RequestPermissions(env_, app_->activity->clazz, {kMetaBodyPermission});
  }
  XrFrameState fs{XR_TYPE_FRAME_STATE};
  if (!XR_SUCCEEDED(xrWaitFrame(session_, nullptr, &fs))) return;
  const int64_t frame_start_ns = NowNs();
  if (fs.predictedDisplayPeriod > 0) display_hz_ = 1e9f / float(fs.predictedDisplayPeriod);
  loops_++;
  const bool space_warp = SpaceWarpOn();
  if (space_warp && !space_warp_.own()) {   // the runtime may give the period of the app's frames, not the display's
    float hz = 0;
    if (XR_SUCCEEDED(xrGetDisplayRefreshRateFB_(session_, &hz)) && hz > 0) display_hz_ = hz;
  }
  if (!space_warp) space_warp_.Forget();
  bool warp_repeat = false;   // this frame shows the same picture as the one before
  xrBeginFrame(session_, nullptr);

  XrCompositionLayerProjectionView pv[2] = {{XR_TYPE_COMPOSITION_LAYER_PROJECTION_VIEW},
                                            {XR_TYPE_COMPOSITION_LAYER_PROJECTION_VIEW}};
  XrCompositionLayerProjection layer{XR_TYPE_COMPOSITION_LAYER_PROJECTION};
  XrCompositionLayerQuad quad{XR_TYPE_COMPOSITION_LAYER_QUAD};
  // Desktop mode: the virtual screen. Then, last, the controller ray and the controller models (their own 
  // projection layer, so that the screen and the panel do not hide them).
  XrCompositionLayerQuad screen{XR_TYPE_COMPOSITION_LAYER_QUAD};
  XrCompositionLayerProjectionView rv[2] = {{XR_TYPE_COMPOSITION_LAYER_PROJECTION_VIEW},
                                            {XR_TYPE_COMPOSITION_LAYER_PROJECTION_VIEW}};
  XrCompositionLayerProjection ray_layer{XR_TYPE_COMPOSITION_LAYER_PROJECTION};
  const XrCompositionLayerBaseHeader* layers[6];
  uint32_t layer_count = 0;

  if (fs.shouldRender) {
    XrSpaceVelocity head_vel{XR_TYPE_SPACE_VELOCITY};
    XrSpaceLocation head{XR_TYPE_SPACE_LOCATION, &head_vel};
    xrLocateSpace(view_space_, base_space_, fs.predictedDisplayTime, &head);
    XrView views[2] = {{XR_TYPE_VIEW}, {XR_TYPE_VIEW}};
    XrViewState vs{XR_TYPE_VIEW_STATE};
    XrViewLocateInfo vli{XR_TYPE_VIEW_LOCATE_INFO};
    vli.viewConfigurationType = XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO;
    vli.displayTime = fs.predictedDisplayTime;
    vli.space = view_space_;  // eye poses relative to the head
    uint32_t vc = 0;
    xrLocateViews(session_, &vli, &vs, 2, &vc, views);
    display_time_ = fs.predictedDisplayTime;
    ReapRetired(false);
    const bool desktop = Desktop();
    const bool video_ready = video_ready_;
    if (!video_ready)
      for (int e = 0; e < 2; e++) ReleaseVideo(e);   // the PC is gone: no frozen picture
    bool streaming = net_.connected() && video_[0].image && (desktop || video_[1].image);
    const bool show_desktop = streaming && desktop && desktop_sc_.handle;
    // The floor-level space may stay where it was (Quest's does): what was put in front of the user is put there again.
    if (recentre_at_ && fs.predictedDisplayTime >= recentre_at_) {
      recentre_at_ = 0;
      panel_shown_ = desktop_placed_ = false;
    }
    if (show_desktop && !desktop_placed_) {
      PlaceDesktop(head.pose);
    }
    // The PC renders from the pose predicted for when its picture will be shown; the runtime reprojects what is
    // left of the prediction error.
    const XrTime target = fs.predictedDisplayTime + (streaming && !desktop ? horizon_ns_ : 0);
    XrSpaceVelocity pred_vel{XR_TYPE_SPACE_VELOCITY};
    XrSpaceLocation pred{XR_TYPE_SPACE_LOCATION, &pred_vel};
    if (target == fs.predictedDisplayTime || !XR_SUCCEEDED(xrLocateSpace(view_space_, base_space_, target, &pred))) {
      pred = head;
      pred_vel = head_vel;
      pred.next = &pred_vel;
    }
    if (htc_ && PredictHead(fs.predictedDisplayTime, target - fs.predictedDisplayTime, head, &pred, &pred_vel))
      pred.next = &pred_vel;
    nlp::Tracking t = ReadTracking(target, fs.predictedDisplayTime, pred, pred_vel);
    const uint32_t bare = VrHome() && (!streaming || desktop) ? HandsAsControllers(target, pred.pose, &t) : 0;
    // The inputs as they are, for the controllers' models: the menu takes some away from the game below.
    float inputs[2][Scene::kInputs];
    for (int h = 0; h < 2; h++) {
      const nlp::ControllerState& c = t.hand[h];
      auto on = [&](uint32_t b) { return c.buttons & b ? 1.0f : 0.0f; };
      const float v[Scene::kInputs] = {c.trigger, c.grip, on(nlp::kBtnA), on(nlp::kBtnB), on(nlp::kBtnMenu),
                                       0.5f + c.stick_x / 2, 0.5f - c.stick_y / 2, on(nlp::kBtnStickClick)};
      std::copy(v, v + Scene::kInputs, inputs[h]);
    }
    bool panel = UpdatePanel(t, head, streaming);
    const int64_t now_ns = NowNs();
    const float dt = last_frame_ns_ ? std::min(0.1f, float(now_ns - last_frame_ns_) / 1e9f) : 0.0f;
    last_frame_ns_ = now_ns;
    bar_shown_ = show_desktop && !panel && panel_ok_;
    if (bar_shown_ && !UpdateDesktopBar(t)) UpdateDesktopPointer(t, dt);
    for (int h = 0; h < 2; h++)
      if (bare & (1u << h)) t.hand[h] = {};   // for the menus only: the PC gets the hands themselves, and no model is drawn
    if (net_.connected()) {
      SendInfoIfChanged(views, fs);
      if (!desktop) {
        const int64_t req = tracking_request_.exchange(-1);
        if (req >= 0) {
          cfg_.tracking = uint32_t(req);
          ConfigureTracking(cfg_.tracking);
        }
        net_.Send(nlp::kTracking, &t, sizeof t);
        if (cfg_.tracking & nlp::kTrackGaze) SendGaze(target);
        nlp::Face face;
        if (body_face_.ReadFace(view_space_, target, &face)) net_.Send(nlp::kFace, &face, sizeof face);
        nlp::Body body;
        if (body_face_.ReadBody(base_space_, target, &body)) net_.Send(nlp::kBody, &body, sizeof body);
        nlp::Hands hands;
        if ((cfg_.tracking & nlp::kTrackHands) && body_face_.ReadHands(base_space_, target, &hands))
          net_.Send(nlp::kHands, &hands, sizeof hands);
        if (capsense_.available() &&
            capsense_.Read((cfg_.tracking & nlp::kTrackCapsense) != 0, grip_space_, fs.predictedDisplayTime, finger_range_, &hands))
          net_.Send(nlp::kFingers, &hands, sizeof hands);
      }
    } else {
      info_sent_ = false;
      TestTracking(target);
    }
    SendStats();
    // Last thing before drawing: a picture decoded while the tracking was read and sent is shown now, not one display
    // frame later.
    if (video_ready && desktop) {
      // One picture: the newest decoded one (the screen does not need a jitter buffer).
      uint32_t after = video_[0].image ? video_[0].pose.frame + 1 : 0;
      if (UpdateVideo(0, after, 0)) CountSlack(video_[0].pose.ready_ns);
    } else if (video_ready) {
      pick_ns_ += NowNs() - frame_start_ns;
      picks_++;
      UpdateVideoPair();
    }
    UpdatePrediction(fs);
    // Once per frame: about 30 frames (a third of a second at 90 Hz) to reach a new sharpening strength.
    sharp_shown_ += (sharpen_ / 100.0f - sharp_shown_) * 0.1f;

    // The real room in place of NewLink's own (`room`), or of a game's key colour (`keyed`): there the boundary stays.
    const bool home = desktop || (!video_[0].image && !video_[1].image);
    const bool key_wanted = menu_settings_.key && !desktop && video_[0].image && video_[1].image;
    if (key_wanted && !key_program_tried_) {
      key_program_tried_ = true;
      key_program_ = LinkVideo("#define KEY 1\n");
      key_disc_program_ = LinkVideo("#define KEY 1\n#define DISC 1\n");
    }
    const bool see = passthrough_.Show(home ? menu_settings_.passthrough : key_wanted && key_program_);
    const bool room = see && home, keyed = see && !home;
    passthrough_.HideBoundary(room, now_ns);
    if (see && passthrough_.Layer()) layers[layer_count++] = passthrough_.Layer();
    if (panel_ok_ && !room && (desktop || !video_[0].image || !video_[1].image)) scene_.DrawSky();
    for (int e = 0; e < 2; e++) {
      Swapchain& sc = swapchains_[e];
      uint32_t idx = 0;
      XrSwapchainImageAcquireInfo ai{XR_TYPE_SWAPCHAIN_IMAGE_ACQUIRE_INFO};
      xrAcquireSwapchainImage(sc.handle, &ai, &idx);
      XrSwapchainImageWaitInfo wi{XR_TYPE_SWAPCHAIN_IMAGE_WAIT_INFO};
      wi.timeout = XR_INFINITE_DURATION;
      xrWaitSwapchainImage(sc.handle, &wi);
      XrPosef head_pose = head.pose;
      const bool vr_video = video_[e].image && !desktop;
      GLuint moves = 0;   // NewLink's own space warp: this picture was already shown, its grid moves on
      if (space_warp && vr_video && space_warp_.own()) {
        warp_again_[e] = video_[e].pose.frame == warp_shown_[e] ? warp_again_[e] + 1 : 0;
        if (warp_again_[e]) {
          space_warp_.Measure(e);
          moves = space_warp_.Moves(e);
        }
      }
      glBindFramebuffer(GL_FRAMEBUFFER, sc.fbos[idx]);
      // Without a game's picture, NewLink's own world at the size the runtime recommends, in a corner of an image as
      // large as the video: at 2208 px it took a PICO 4 more than a display frame.
      const int w = vr_video ? sc.width : std::min(sc.width, int(rec_width_));
      const int h = vr_video ? sc.height : std::min(sc.height, int(rec_height_));
      glViewport(0, 0, w, h);
      if (vr_video) head_pose = GetPose(video_[e].pose.pose);  // shown where it was rendered: the runtime reprojects
      XrPosef eye_pose = Compose(head_pose, views[e].pose);
      XrFovf layer_fov = views[e].fov;
      if (vr_video && info_sent_) {
        // The PC renders each eye from the head moved by half the IPD along x, unrotated, with the field of view
        // it reports in StreamConfig (SteamVR's actual projection, a little wider than the display): the layer must
        // say exactly that, or the picture is stretched and the two eyes do not line up.
        float half = std::fabs(sent_info_.eye_offset[1][0] - sent_info_.eye_offset[0][0]) / 2;
        XrPosef eye_local{{0, 0, 0, 1}, {e == 0 ? -half : half, 0, 0}};
        eye_pose = Compose(head_pose, eye_local);
        const float* f = cfg_.fov[e];
        if (f[1] > 0 && f[2] > 0) layer_fov = {std::atan(f[0]), std::atan(f[1]), std::atan(f[2]), std::atan(f[3])};
        else layer_fov = {sent_info_.fov[e][0], sent_info_.fov[e][1], sent_info_.fov[e][2], sent_info_.fov[e][3]};
      }
      if (vr_video) {
        const bool up = !keyed && upscale_program_ && cfg_.width && sc.width > int(cfg_.width) && upscale_on_ && !warp_.on && !fovea_.on();
        const FramePose& shown = video_[e].pose;
        // Foveated: the low picture over the whole view, then the disc on top: 1.8 ms of GPU per eye on a PICO 4 Pro
        // against 2.05 for one shader doing both. With that one the runtime kept switching its super resolution on and off.
        for (int pass = 0; pass < (fovea_.on() ? 2 : 1); pass++) {
          const bool disc = pass == 1;
          const GLuint prog = keyed ? (disc ? key_disc_program_ : key_program_) : disc ? disc_program_ : up ? upscale_program_ : program_;
          glUseProgram(prog);
          if (keyed) {
            const ChromaKey k = ChromaKey::Make(menu_settings_.key_color, menu_settings_.key_tolerance);
            glUniform3fv(glGetUniformLocation(prog, "key_rgb"), 1, k.rgb);
            glUniform4f(glGetUniformLocation(prog, "key_ycc"), k.y, k.cb, k.cr, k.y_weight);
            glUniform2f(glGetUniformLocation(prog, "key_range"), k.from, k.to);
          }
          glActiveTexture(GL_TEXTURE0);
          glBindTexture(GL_TEXTURE_EXTERNAL_OES, video_[e].texture);
          glUniform1i(glGetUniformLocation(prog, "tex"), 0);
          const float* used = video_[e].used;
          glUniform2fv(glGetUniformLocation(prog, "used"), 1, used);
          glUniform2f(glGetUniformLocation(prog, "texel"), used[0] / float(cfg_.width ? cfg_.width : sc.width),
                      used[1] / float(cfg_.height ? cfg_.height : sc.height));
          glUniform1f(glGetUniformLocation(prog, "sharp"), fovea_.on() && !disc ? 0.0f : sharp_shown_);
          glUniform1f(glGetUniformLocation(prog, "sharp_over"), kSharpOvershoot);
          if (warp_.on) glUniform4f(glGetUniformLocation(prog, "warp"), warp_.h, warp_.k, warp_.q, 1.0f / warp_.r);
          else glUniform4f(glGetUniformLocation(prog, "warp"), 0, 0, 0, 1);
          // The centre zone aligned on whole pixels exactly as the PC did (EdgeWarp::Align).
          const int full = int(cfg_.output_size ? cfg_.output_size : sc.width);
          const bool round = warp_.on && shown.round;
          const auto align = [&](float c) { return round ? nlp::oval::Align(c, warp_.k, warp_.r, full) : warp_.Align(c, full); };
          glUniform3f(glGetUniformLocation(prog, "fovea"), align(shown.fovea[0]), align(shown.fovea[1]), warp_.edge);
          glUniform1f(glGetUniformLocation(prog, "oval"), round ? 1.0f : 0.0f);
          // Where this pass draws in the view (area), and where the view lies in the decoded picture (part).
          float area[4] = {0, 0, 1, 1}, part[4] = {0, 0, 0, 0};
          if (fovea_.on()) {
            const float size = float(fovea_.full), w = float(fovea_.width()), h = float(fovea_.height()), side = float(fovea_.inset) / size;
            const auto left = [&](int a) { return fovea_.Origin(uint8_t(std::lround(shown.fovea[a] * 255))); };
            const int x = left(0), y = left(1);
            const float low[4] = {float(fovea_.low) / w, float(fovea_.low) / h, 0, 0};
            const float inset[4] = {size / w, size / h, float(fovea_.low + nlp::Fovea::kGap - x) / w, float(-y) / h};
            std::copy_n(disc ? inset : low, 4, part);
            if (disc) {
              area[0] = float(x) / size; area[1] = 1 - float(y) / size - side; area[2] = area[3] = side;
              glUniform4f(glGetUniformLocation(prog, "disc"), float(x) / size + side / 2, float(y) / size + side / 2,
                          fovea_.Radius() / size, side / 2);
            }
          }
          glUniform4fv(glGetUniformLocation(prog, "area"), 1, area);
          glUniform4fv(glGetUniformLocation(prog, "part"), 1, part);
          glUniform1f(glGetUniformLocation(prog, "tint"), fovea_tint_ / 100.0f);
          glUniform1i(glGetUniformLocation(prog, "color_mode"),
                      menu_settings_.color >= 0 ? menu_settings_.color : int(cfg_.color_mode <= 2 ? cfg_.color_mode : 0));
          glUniform1f(glGetUniformLocation(prog, "saturation"),
                      cfg_.saturation ? float(std::min(300u, cfg_.saturation)) / 100.0f : 1.4f);
          glUniform1i(glGetUniformLocation(prog, "moves"), 1);   // never the video's unit: another kind of sampler
          glUniform1f(glGetUniformLocation(prog, "ahead"),
                      moves ? nlw::Ahead(warp_again_[e]) : 0.0f);
          if (moves) {
            glActiveTexture(GL_TEXTURE1);
            glBindTexture(GL_TEXTURE_2D, moves);
            glActiveTexture(GL_TEXTURE0);
            if (e == 0 && !disc) warp_frames_++;
          }
          const int grid = warp_.on || moves ? kWarpGrid : disc ? 1 : 0;
          glUniform1i(glGetUniformLocation(prog, "grid"), grid);
          glBindVertexArray(vao_);
          if (disc && !keyed) {   // its rim fades into the low picture; the layer's own alpha stays
            glEnable(GL_BLEND);
            glBlendFuncSeparate(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA, GL_ZERO, GL_ONE);
          }
          glDrawArrays(GL_TRIANGLES, 0, grid ? grid * grid * 6 : 3);
          glDisable(GL_BLEND);
        }
        if (panel) scene_.DrawVeil(0.55f);
      } else if (room) {
        glClearColor(0, 0, 0, 0);
        glClear(GL_COLOR_BUFFER_BIT);
      } else if (panel_ok_) {
        scene_.DrawRoom(Compose(grid_inv_, eye_pose), views[e].fov);
      } else {
        glClearColor(0.005f, 0.01f, 0.04f, 1);
        glClear(GL_COLOR_BUFFER_BIT);
      }
      ray_eye_[e] = Compose(head.pose, views[e].pose);   // the controllers' layer: the current head, even over video
      ray_fov_[e] = views[e].fov;
      if (space_warp && vr_video) {
        const FramePose& p = video_[e].pose;
        if (p.frame == warp_shown_[e]) {
          warp_repeat = true;
        } else {
          warp_shown_[e] = p.frame;
          const XrQuaternionf& q = eye_pose.orientation;
          const nlw::PictureView view{{q.x, q.y, q.z, q.w}, {std::tan(layer_fov.angleLeft), std::tan(layer_fov.angleRight),
                                                            std::tan(layer_fov.angleUp), std::tan(layer_fov.angleDown)}};
          space_warp_.Update(session_, e, sc.images[idx].image, view, p.pose_time, int64_t(2e9f / display_hz_));
        }
      }
      glBindFramebuffer(GL_FRAMEBUFFER, 0);
      XrSwapchainImageReleaseInfo ri{XR_TYPE_SWAPCHAIN_IMAGE_RELEASE_INFO};
      xrReleaseSwapchainImage(sc.handle, &ri);
      pv[e].pose = eye_pose;
      pv[e].fov = layer_fov;
      pv[e].subImage.swapchain = sc.handle;
      pv[e].subImage.imageRect = {{0, 0}, {w, h}};
    }
    // Video sharpness: the runtime's super-sampling and sharpening of the projection layer. Test switch:
    // `setprop debug.newlink.layerfx 0|1|2` (none, normal, quality), read once per second.
    static XrCompositionLayerSettingsFB fx{XR_TYPE_COMPOSITION_LAYER_SETTINGS_FB};
    {
      int64_t now = NowNs();
      if (now - layer_fx_read_ns_ > 1000000000) {
        layer_fx_read_ns_ = now;
        char p[PROP_VALUE_MAX] = "";
        uint32_t want = 2;
        if (__system_property_get("debug.newlink.layerfx", p) > 0 && p[0] >= '0' && p[0] <= '2') want = uint32_t(p[0] - '0');
        if (want != layer_fx_) LOGI("video sharpening: %u", want);
        layer_fx_ = want;
        uint32_t keep = std::clamp(cfg_.video_buffer, 1u, nlp::kMaxVideoBuffer);
        if (__system_property_get("debug.newlink.keep", p) > 0 && p[0] >= '0' && p[0] <= '3') keep = uint32_t(p[0] - '0');
        if (keep != keep_frames_) LOGI("video jitter buffer: %u", keep);
        keep_frames_ = keep;
        // Both eyes switch to a new picture together (default); `setprop debug.newlink.pair 0` lets each eye take
        // its own as soon as it is decoded, as before 0.1.2 (for comparisons).
        bool pair = !(__system_property_get("debug.newlink.pair", p) > 0 && p[0] == '0');
        if (pair != pair_eyes_) LOGI("eyes switch pictures together: %s", pair ? "yes" : "no");
        pair_eyes_ = pair;
        // Full strength by default, also under PICO's super resolution, which alone left the picture softer than
        // PICO Connect's. In blind captures of the same view at 2208 px (VRChat, 2026-12-03), 100 % with edges
        // overshooting by a quarter (kSharpOvershoot) kept about twice the fine detail of 50 %, with no visible
        // halo or added noise. Otherwise the menu's choice, or the PC's.
        sharpen_by_runtime_ = PicoSrOnVideo() || MetaFilterOnVideo();
        pc_sharpen_ = cfg_.sharpen ? std::min(100u, cfg_.sharpen - 1) : 100;
        // Under PICO's super resolution the menu's sharpness goes to the PC (SendInfoIfChanged): our shader stays off.
        uint32_t sh = sharpen_by_runtime_ ? 0 : menu_settings_.sharpen >= 0 ? uint32_t(menu_settings_.sharpen) : pc_sharpen_;
        if (__system_property_get("debug.newlink.sharpen", p) > 0) sh = uint32_t(std::min(100, std::max(0, std::atoi(p))));
        if (sh != sharpen_) LOGI("video sharpening (shader): %u", sh);
        sharpen_ = sh;
        uint32_t pr = 100;
        if (__system_property_get("debug.newlink.predict", p) > 0) pr = uint32_t(std::min(150, std::max(0, std::atoi(p))));
        if (pr != predict_pct_) LOGI("pose prediction: %u%% of the latency", pr);
        predict_pct_ = pr;
        // Test: `setprop debug.newlink.fovea_tint 25` tints the foveated sharp zone (percent), 0 turns it off.
        uint32_t ft = 0;
        if (__system_property_get("debug.newlink.fovea_tint", p) > 0) ft = uint32_t(std::min(100, std::max(0, std::atoi(p))));
        if (ft != fovea_tint_) LOGI("sharp zone tint: %u%%", ft);
        fovea_tint_ = ft;
        uint32_t gg = 100;
        if (__system_property_get("debug.newlink.gaze_gain", p) > 0) gg = uint32_t(std::min(300, std::max(10, std::atoi(p))));
        if (gg != gaze_gain_) LOGI("gaze reach: %u%%", gg);
        gaze_gain_ = gg;
        bool up = __system_property_get("debug.newlink.upscale", p) > 0 && p[0] == '1';
        if (up != upscale_on_) LOGI("upscaling: %s", up ? "edge-adaptive" : "bilinear");
        upscale_on_ = up;
      }
      fx.layerFlags = layer_fx_ == 2 ? XR_COMPOSITION_LAYER_SETTINGS_QUALITY_SUPER_SAMPLING_BIT_FB |
                                           XR_COMPOSITION_LAYER_SETTINGS_QUALITY_SHARPENING_BIT_FB
                    : layer_fx_ == 1 ? XR_COMPOSITION_LAYER_SETTINGS_NORMAL_SUPER_SAMPLING_BIT_FB |
                                           XR_COMPOSITION_LAYER_SETTINGS_NORMAL_SHARPENING_BIT_FB
                                     : 0;
      layer.next = (xr_.fb_layer_settings && video_[0].image && !desktop && layer_fx_) ? &fx : nullptr;
    }
    // PICO's super resolution of the video (see pico_sr_ and PicoSrOnVideo). It
    // replaces the runtime's FB super-sampling, which would filter the same picture a second time.
    static nlv::XrLayerSettingsPico sr{nlv::kTypeLayerSettingsPico};
    if (video_[0].image && !see && PicoSrOnVideo()) {   // it may not keep the transparency the real room needs
      sr.next = nullptr;
      sr.layerFlags = pico_sr_ == 2 ? nlv::kLayerSettingsNeuralSuperResolutionPico : nlv::kLayerSettingsSuperResolutionPico;
      layer.next = &sr;
    }
    if (space_warp && video_[0].image && video_[1].image) {
      for (int e = 0; e < 2; e++) pv[e].next = space_warp_.Info(e, warp_repeat);
      if (pv[0].next) warp_frames_++;
      if (warp_repeat) warp_repeats_++;
    }
    layer.layerFlags = see ? XR_COMPOSITION_LAYER_BLEND_TEXTURE_SOURCE_ALPHA_BIT : 0;   // premultiplied
    layer.space = base_space_;
    layer.viewCount = 2;
    layer.views = pv;
    layers[layer_count++] = reinterpret_cast<XrCompositionLayerBaseHeader*>(&layer);
    if (show_desktop) {
      DrawDesktop();
      // Quality super-sampling: text seen from a distance shimmers less.
      static XrCompositionLayerSettingsFB sfx{XR_TYPE_COMPOSITION_LAYER_SETTINGS_FB};
      sfx.layerFlags = XR_COMPOSITION_LAYER_SETTINGS_QUALITY_SUPER_SAMPLING_BIT_FB;
      screen.next = xr_.fb_layer_settings ? &sfx : nullptr;
      screen.space = base_space_;
      screen.eyeVisibility = XR_EYE_VISIBILITY_BOTH;
      screen.subImage.swapchain = desktop_sc_.handle;
      screen.subImage.imageRect = {{0, 0}, {desktop_sc_.width, desktop_sc_.height}};
      screen.pose = desktop_pose_;
      screen.size = DesktopSize();
      layers[layer_count++] = reinterpret_cast<XrCompositionLayerBaseHeader*>(&screen);
      if (bar_shown_) {   // the panel's bottom strip (its bar, painted alone), under the screen
        uint32_t idx = 0;
        XrSwapchainImageAcquireInfo ai{XR_TYPE_SWAPCHAIN_IMAGE_ACQUIRE_INFO};
        xrAcquireSwapchainImage(panel_sc_.handle, &ai, &idx);
        XrSwapchainImageWaitInfo wi{XR_TYPE_SWAPCHAIN_IMAGE_WAIT_INFO};
        wi.timeout = XR_INFINITE_DURATION;
        xrWaitSwapchainImage(panel_sc_.handle, &wi);
        glBindFramebuffer(GL_FRAMEBUFFER, panel_sc_.fbos[idx]);
        glViewport(0, 0, panel_sc_.width, panel_sc_.height);
        panel_.Draw();
        glBindFramebuffer(GL_FRAMEBUFFER, 0);
        XrSwapchainImageReleaseInfo ri{XR_TYPE_SWAPCHAIN_IMAGE_RELEASE_INFO};
        xrReleaseSwapchainImage(panel_sc_.handle, &ri);
        static XrCompositionLayerQuad bar{XR_TYPE_COMPOSITION_LAYER_QUAD};
        bar.layerFlags = XR_COMPOSITION_LAYER_BLEND_TEXTURE_SOURCE_ALPHA_BIT;
        bar.space = base_space_;
        bar.eyeVisibility = XR_EYE_VISIBILITY_BOTH;
        bar.subImage.swapchain = panel_sc_.handle;
        bar.subImage.imageRect = {{0, 0}, {panel_sc_.width, panel_.DesktopStrip()}};   // GL: row 0 is the bottom
        bar.pose = bar_pose_;
        bar.size = {Panel::kMetersWide, BarHigh()};
        layers[layer_count++] = reinterpret_cast<XrCompositionLayerBaseHeader*>(&bar);
      }
    }
    if (menu_settings_.performance && streaming && !desktop && !panel && (t.hand[0].buttons & t.hand[1].buttons & nlp::kBtnStickClick)) {
      menu_settings_.performance = 0;   // both sticks pressed: away at once, back from the menu
      SaveMenuSettings();
    }
    XrVector3f left_hand;
    if (menu_settings_.performance && panel_ok_ && streaming && !desktop && !panel &&
        LeftHand(t, fs.predictedDisplayTime, &left_hand)) {
      if (panel_.UpdatePerformance(performance_)) {   // once a second: the runtime shows the last image meanwhile
        uint32_t idx = 0;
        XrSwapchainImageAcquireInfo ai{XR_TYPE_SWAPCHAIN_IMAGE_ACQUIRE_INFO};
        xrAcquireSwapchainImage(panel_sc_.handle, &ai, &idx);
        XrSwapchainImageWaitInfo wi{XR_TYPE_SWAPCHAIN_IMAGE_WAIT_INFO};
        wi.timeout = XR_INFINITE_DURATION;
        xrWaitSwapchainImage(panel_sc_.handle, &wi);
        glBindFramebuffer(GL_FRAMEBUFFER, panel_sc_.fbos[idx]);
        glViewport(0, 0, panel_sc_.width, panel_sc_.height);
        panel_.DrawPerformance();
        glBindFramebuffer(GL_FRAMEBUFFER, 0);
        XrSwapchainImageReleaseInfo ri{XR_TYPE_SWAPCHAIN_IMAGE_RELEASE_INFO};
        xrReleaseSwapchainImage(panel_sc_.handle, &ri);
      }
      static XrCompositionLayerQuad overlay{XR_TYPE_COMPOSITION_LAYER_QUAD};
      overlay.layerFlags = XR_COMPOSITION_LAYER_BLEND_TEXTURE_SOURCE_ALPHA_BIT;
      overlay.space = base_space_;
      overlay.eyeVisibility = XR_EYE_VISIBILITY_BOTH;
      overlay.subImage.swapchain = panel_sc_.handle;
      overlay.subImage.imageRect = {{0, panel_sc_.height - Panel::kPerfHigh}, {Panel::kPerfWide, Panel::kPerfHigh}};
      overlay.pose = OverlayByHand(head.pose.position, left_hand);
      overlay.size = {0.18f, 0.18f * Panel::kPerfHigh / Panel::kPerfWide};
      layers[layer_count++] = reinterpret_cast<XrCompositionLayerBaseHeader*>(&overlay);
    }
    if (panel) {
      uint32_t idx = 0;
      XrSwapchainImageAcquireInfo ai{XR_TYPE_SWAPCHAIN_IMAGE_ACQUIRE_INFO};
      xrAcquireSwapchainImage(panel_sc_.handle, &ai, &idx);
      XrSwapchainImageWaitInfo wi{XR_TYPE_SWAPCHAIN_IMAGE_WAIT_INFO};
      wi.timeout = XR_INFINITE_DURATION;
      xrWaitSwapchainImage(panel_sc_.handle, &wi);
      glBindFramebuffer(GL_FRAMEBUFFER, panel_sc_.fbos[idx]);
      glViewport(0, 0, panel_sc_.width, panel_sc_.height);
      panel_.Draw();
      glBindFramebuffer(GL_FRAMEBUFFER, 0);
      XrSwapchainImageReleaseInfo ri{XR_TYPE_SWAPCHAIN_IMAGE_RELEASE_INFO};
      xrReleaseSwapchainImage(panel_sc_.handle, &ri);
      quad.layerFlags = XR_COMPOSITION_LAYER_BLEND_TEXTURE_SOURCE_ALPHA_BIT;
      quad.space = base_space_;
      quad.eyeVisibility = XR_EYE_VISIBILITY_BOTH;
      quad.subImage.swapchain = panel_sc_.handle;
      quad.subImage.imageRect = {{0, 0}, {panel_sc_.width, panel_sc_.height}};
      quad.pose = panel_pose_;
      quad.size = {Panel::kMetersWide, Panel::kMetersHigh};
      layers[layer_count++] = reinterpret_cast<XrCompositionLayerBaseHeader*>(&quad);
    }
    // Over everything: the ray (over the panel or the virtual screen), and the controllers in NewLink's own world (the PC list, the
    // home screen, the wait for SteamVR, the desktop, the menu over the game; not over the game alone, which draws
    // its own hands). Their own projection layer, so that the panel and the screen do not hide them.
    const bool ray = ray_hit_ && (panel || show_desktop);
    bool hands[2] = {};
    if (panel || !streaming || show_desktop)
      for (int h = 0; h < 2; h++) hands[h] = scene_.HasControllers() && (t.hand[h].flags & 2);
    if (ray || hands[0] || hands[1]) {
      for (int e = 0; e < 2; e++) {
        Swapchain& sc = ray_sc_[e];
        const int w = std::min(swapchains_[e].width, int(rec_width_)), h = std::min(swapchains_[e].height, int(rec_height_));
        if (sc.width != w || sc.height != h) {
          if (sc.handle) {
            for (GLuint f : sc.fbos) glDeleteFramebuffers(1, &f);
            xrDestroySwapchain(sc.handle);
            sc = Swapchain{};
          }
          MakeSwapchain(sc, w, h);
          // A depth buffer for the controller models, shared by the swapchain's images; 4x MSAA when the GPU can
          // resolve on the tile, else single-sampled (the colour as MakeSwapchain attached it).
          if (!ray_depth_[e]) glGenRenderbuffers(1, &ray_depth_[e]);
          bool msaa = true;
          for (size_t i = 0; i < sc.fbos.size(); i++) {
            glBindFramebuffer(GL_FRAMEBUFFER, sc.fbos[i]);
            msaa = msaa && scene_.AttachMultisampled(sc.images[i].image, ray_depth_[e], sc.width, sc.height);
          }
          if (!msaa) {
            glBindRenderbuffer(GL_RENDERBUFFER, ray_depth_[e]);
            glRenderbufferStorage(GL_RENDERBUFFER, GL_DEPTH_COMPONENT24, sc.width, sc.height);
            for (size_t i = 0; i < sc.fbos.size(); i++) {
              glBindFramebuffer(GL_FRAMEBUFFER, sc.fbos[i]);
              glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, sc.images[i].image, 0);
              glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_RENDERBUFFER, ray_depth_[e]);
            }
          }
          if (e == 0) LOGI("overlay layer %dx%d, %s", sc.width, sc.height, msaa ? "4x MSAA" : "no MSAA");
          glBindFramebuffer(GL_FRAMEBUFFER, 0);
        }
        uint32_t idx = 0;
        XrSwapchainImageAcquireInfo ai{XR_TYPE_SWAPCHAIN_IMAGE_ACQUIRE_INFO};
        xrAcquireSwapchainImage(sc.handle, &ai, &idx);
        XrSwapchainImageWaitInfo wi{XR_TYPE_SWAPCHAIN_IMAGE_WAIT_INFO};
        wi.timeout = XR_INFINITE_DURATION;
        xrWaitSwapchainImage(sc.handle, &wi);
        glBindFramebuffer(GL_FRAMEBUFFER, sc.fbos[idx]);
        glViewport(0, 0, sc.width, sc.height);
        glClearColor(0, 0, 0, 0);
        glClearDepthf(1);
        glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
        if (ray) scene_.DrawRay(ray_eye_[e], ray_fov_[e], ray_from_, ray_to_);
        for (int h = 0; h < 2; h++)
          if (hands[h]) {
            scene_.DrawController(ray_eye_[e], ray_fov_[e], h, htc_ ? Compose(GetPose(t.hand[h].pose), kViveGripFix) : GetPose(t.hand[h].pose), inputs[h]);
            scene_.DrawBattery(ray_eye_[e], ray_fov_[e], h, GetPose(t.hand[h].pose), controller_battery_[h].percent);
          }
        const GLenum depth = GL_DEPTH_ATTACHMENT;   // never written back to memory
        glInvalidateFramebuffer(GL_FRAMEBUFFER, 1, &depth);
        glBindFramebuffer(GL_FRAMEBUFFER, 0);
        XrSwapchainImageReleaseInfo ri{XR_TYPE_SWAPCHAIN_IMAGE_RELEASE_INFO};
        xrReleaseSwapchainImage(sc.handle, &ri);
        rv[e].pose = ray_eye_[e];
        rv[e].fov = ray_fov_[e];
        rv[e].subImage.swapchain = sc.handle;
        rv[e].subImage.imageRect = {{0, 0}, {sc.width, sc.height}};
      }
      ray_layer.layerFlags = XR_COMPOSITION_LAYER_BLEND_TEXTURE_SOURCE_ALPHA_BIT;
      ray_layer.space = base_space_;
      ray_layer.viewCount = 2;
      ray_layer.views = rv;
      layers[layer_count++] = reinterpret_cast<XrCompositionLayerBaseHeader*>(&ray_layer);
    }
  }
  XrFrameEndInfo fe{XR_TYPE_FRAME_END_INFO};
  // Local dimming (Quest Pro): the runtime turns it on only for apps that ask, frame by frame.
  XrLocalDimmingFrameEndInfoMETA dimming{XR_TYPE_LOCAL_DIMMING_FRAME_END_INFO_META};
  dimming.localDimmingMode = menu_settings_.dimming ? XR_LOCAL_DIMMING_MODE_ON_META : XR_LOCAL_DIMMING_MODE_OFF_META;
  if (xr_.local_dimming) fe.next = &dimming;
  fe.displayTime = fs.predictedDisplayTime;
  fe.environmentBlendMode = passthrough_.BlendMode();
  fe.layerCount = layer_count;
  fe.layers = layers;
  if (XR_FAILED(xrEndFrame(session_, &fe)) && pv[0].next) space_warp_.Fail("the runtime refused the frame");
}

bool App::Init() {
  char model[PROP_VALUE_MAX] = "";
  __system_property_get("ro.product.model", model);
  // Tests: `setprop debug.newlink.model "Quest 3"` reports another model, to try the driver's headset switch.
  char test_model[PROP_VALUE_MAX] = "";
  if (__system_property_get("debug.newlink.model", test_model) > 0) std::strcpy(model, test_model);
  device_name_ = model[0] ? model : "PICO";
  app_->activity->vm->AttachCurrentThread(&env_, nullptr);
  if (!InitXr()) return false;
  // Ask for the microphone, and PICO's face and eye data where the runtime has them, at start: the headset's
  // permission dialogs pause the app, better now than mid-game.
  if (body_face_.fb_face_available() || body_face_.fb_eyes_available())   // Meta Quest Pro
    RequestPermissions(env_, app_->activity->clazz, {kMicPermission, kMetaFacePermission, kMetaEyePermission});
  else if (body_face_.face_available())
    RequestPermissions(env_, app_->activity->clazz, {kMicPermission, kPicoFacePermission, kPicoEyePermission});
  else if (has_eye_gaze_)   // eye tracking without PICO's face data: the foveated encoding's gaze
    RequestPermissions(env_, app_->activity->clazz, {kMicPermission, kPicoEyePermission, kMetaEyePermission, kAndroidXrEyePermission});
  else
    RequestPermissions(env_, app_->activity->clazz, {kMicPermission});
  panel_ok_ = scene_.Init() && panel_.Init(env_, app_->activity->clazz) && MakeSwapchain(panel_sc_, Panel::kWidth, Panel::kHeight);
  if (!panel_ok_) LOGE("panel unavailable");
  const char* look = ControllerModel(device_name_);
  LOGI("controller models: %s", look && scene_.LoadControllers(app_->activity->assetManager, look) ? look : "none");
  const std::string files = app_->activity->internalDataPath ? app_->activity->internalDataPath : ".";
  menu_settings_path_ = files + "/menu-settings.txt";
  menu_settings_.Load(menu_settings_path_);
  ApplyMenuSettings();
  links::Init(app_->activity->vm, app_->activity->clazz);
  StartSharedControl(files, device_name_);
  control_.SetCapabilities(caps_);
  SaveCapabilities(files, caps_);   // for the window, which has no OpenXR session to read them
  device_.Start(app_->activity->vm, app_->activity->clazz);
  // Started from the window's "SteamVR" choice: the stream opens at once.
  StartStream();
  LOGI("ready: %s", device_name_.c_str());
  return true;
}

void App::Run() {
  while (!app_->destroyRequested && !quit_) {
    int events;
    android_poll_source* source;
    while (ALooper_pollOnce(session_running_ ? 0 : 100, nullptr, &events, reinterpret_cast<void**>(&source)) >= 0) {
      if (source) source->process(app_, source);
      if (app_->destroyRequested) break;
    }
    PollXrEvents();
    if (session_running_) Frame();
    int64_t now = NowNs();
    if (now - last_audio_check_ns_ > 250000000) {  // also while nothing is rendered, so the microphone stops
      last_audio_check_ns_ = now;
      UpdateAudio();
    }
  }
}

void App::Shutdown() {
  StopStream();
  device_.Stop();
  net_.Stop();
  mic_.Stop();
  audio_out_.Stop();
  ReapRetired(true);
  for (int e = 0; e < 2; e++) {
    ReleaseVideo(e);
    decoders_[e].Stop();
  }
  DestroySwapchains();
  space_warp_.Shutdown();
  panel_.Shutdown();
  if (!panel_sc_.fbos.empty()) glDeleteFramebuffers(GLsizei(panel_sc_.fbos.size()), panel_sc_.fbos.data());
  if (panel_sc_.handle) xrDestroySwapchain(panel_sc_.handle);
  body_face_.Shutdown();
  capsense_.Shutdown();
  passthrough_.HideBoundary(false, NowNs());
  passthrough_.Show(false);
  if (session_) xrDestroySession(session_);
  if (instance_) xrDestroyInstance(instance_);
  if (display_ != EGL_NO_DISPLAY) {
    eglMakeCurrent(display_, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
    if (context_ != EGL_NO_CONTEXT) eglDestroyContext(display_, context_);
    if (surface_ != EGL_NO_SURFACE) eglDestroySurface(display_, surface_);
    eglTerminate(display_);
  }
  wifi_lock_.Release(env_);
  if (env_) app_->activity->vm->DetachCurrentThread();
}

}  // namespace

// Two activities run this code: the floating window (android.app.NativeActivity, window_app.cpp) and the immersive
// SteamVR stream (io.github.imryuma.newlink.StreamActivity, App above).
static bool IsStreamActivity(android_app* app) {
  JNIEnv* env = nullptr;
  app->activity->vm->AttachCurrentThread(&env, nullptr);
  jclass c = env->GetObjectClass(app->activity->clazz);
  jclass cc = env->GetObjectClass(c);
  jstring name = static_cast<jstring>(env->CallObjectMethod(c, env->GetMethodID(cc, "getName", "()Ljava/lang/String;")));
  bool stream = false;
  if (name) {
    const char* s = env->GetStringUTFChars(name, nullptr);
    stream = s && std::strcmp(s, "io.github.imryuma.newlink.StreamActivity") == 0;
    env->ReleaseStringUTFChars(name, s);
    env->DeleteLocalRef(name);
  }
  env->DeleteLocalRef(cc);
  env->DeleteLocalRef(c);
  return stream;
}

void android_main(android_app* app) {
  if (!IsStreamActivity(app)) {
    RunWindowApp(app);
    return;
  }
  App a(app);
  if (a.Init()) a.Run();
  else LOGE("initialisation failed");
  a.Shutdown();
  // Session lost or ended by the runtime: the Java activity must end too, and its last events be answered, or the
  // UI thread (shared with the window) waits for this thread forever at its next pause.
  ANativeActivity_finish(app->activity);
  while (!app->destroyRequested) {
    android_poll_source* source = nullptr;
    if (ALooper_pollOnce(-1, nullptr, nullptr, reinterpret_cast<void**>(&source)) >= 0 && source) source->process(app, source);
  }
}
