// space_warp_gpu_test: how far from the truth NewLink's own space warp (headset/src/space_warp.cpp) moves a picture. Runs
// on a headset's GPU, without a window: a made-up room is drawn, turned as with a stick, and each point of the grid is
// compared with where the next frame really has it. Not part of build.ps1 (needs the NDK and a Snapdragon headset):
//   clang++ --target=aarch64-linux-android29 -std=c++17 -O1 -static-libstdc++ -I <OpenXR include> space_warp_gpu_test.cpp
//     -o space_warp_gpu_test -lEGL -lGLESv3 -llog
//   adb push space_warp_gpu_test /data/local/tmp/ ; adb shell /data/local/tmp/space_warp_gpu_test
#include <EGL/egl.h>
#include <GLES3/gl3.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <vector>

#include "../headset/src/space_warp.cpp"

// A runtime of one image per swapchain, for the warp that hands its vectors to it.
#define FAKE(name, ...) extern "C" XRAPI_ATTR XrResult XRAPI_CALL name(__VA_ARGS__)
FAKE(xrAcquireSwapchainImage, XrSwapchain, const XrSwapchainImageAcquireInfo*, uint32_t* index) { *index = 0; return XR_SUCCESS; }
FAKE(xrWaitSwapchainImage, XrSwapchain, const XrSwapchainImageWaitInfo*) { return XR_SUCCESS; }
FAKE(xrReleaseSwapchainImage, XrSwapchain, const XrSwapchainImageReleaseInfo*) { return XR_SUCCESS; }
FAKE(xrCreateSwapchain, XrSession, const XrSwapchainCreateInfo* ci, XrSwapchain* sc) {
  GLuint t = 0;
  glGenTextures(1, &t);
  glBindTexture(GL_TEXTURE_2D, t);
  glTexStorage2D(GL_TEXTURE_2D, 1, GLenum(ci->format), GLsizei(ci->width), GLsizei(ci->height));
  *sc = reinterpret_cast<XrSwapchain>(uintptr_t(t));
  return XR_SUCCESS;
}
FAKE(xrDestroySwapchain, XrSwapchain) { return XR_SUCCESS; }
FAKE(xrEnumerateSwapchainImages, XrSwapchain sc, uint32_t room, uint32_t* n, XrSwapchainImageBaseHeader* images) {
  *n = 1;
  if (room) reinterpret_cast<XrSwapchainImageOpenGLESKHR*>(images)->image = uint32_t(reinterpret_cast<uintptr_t>(sc));
  return XR_SUCCESS;
}
FAKE(xrEnumerateSwapchainFormats, XrSession, uint32_t room, uint32_t* n, int64_t* formats) {
  *n = 2;
  if (room) { formats[0] = GL_RGBA16F; formats[1] = GL_DEPTH_COMPONENT24; }
  return XR_SUCCESS;
}

namespace {

constexpr int kSize = 2208;
constexpr float kDeg = 3.14159265f / 180;
constexpr int64_t kFrame = 22'222'222;
const float kTan[4] = {-1.2f, 1.0f, 1.05f, -1.15f};

// A room around the eye: plain and textured walls in turn, a plain sky, a floor with little contrast. `spin`: how far the
// game turned the player; `hand`: a textured disc with its own way; `panel`: a menu that stays before the eyes.
const char* kRoomFs = R"(#version 300 es
precision highp float;
uniform vec4 tan4;
uniform mat3 head;
uniform float spin;
uniform float ahead;    // metres walked
uniform vec3 hand;      // NDC and radius
uniform vec3 panel;     // half size in NDC, on
uniform float grain;    // changes with every picture, as video compression does
in vec2 uv;
out vec4 color;
float Hash(vec2 p) { p = fract(p * vec2(123.34, 456.21)); p += dot(p, p + 45.32); return fract(p.x * p.y); }
float Noise(vec2 p) {
  vec2 i = floor(p), f = fract(p);
  f = f * f * (3.0 - 2.0 * f);
  return mix(mix(Hash(i), Hash(i + vec2(1, 0)), f.x), mix(Hash(i + vec2(0, 1)), Hash(i + vec2(1, 1)), f.x), f.y);
}
float Detail(vec2 p) { return 0.5 * Noise(p) + 0.3 * Noise(p * 2.7) + 0.2 * Noise(p * 6.1); }
void main() {
  vec2 at = uv * 2.0 - 1.0;
  vec3 c;
  if (panel.z > 0.0 && all(lessThan(abs(at), panel.xy))) {
    c = vec3(0.08, 0.09, 0.15) + (abs(at.y) < 0.03 ? Detail(at * 60.0) : 0.0);
  } else if (distance(at, hand.xy) < hand.z) {
    c = vec3(0.7, 0.45, 0.3) * (0.4 + Detail((at - hand.xy) * 40.0));
  } else {
    vec3 d = head * vec3(mix(tan4.x, tan4.y, uv.x), mix(tan4.w, tan4.z, uv.y), -1.0);
    float s = sin(spin), k = cos(spin);
    d = vec3(k * d.x - s * d.z, d.y, s * d.x + k * d.z);
    // A round room of 3 m, its floor 1.6 m below.
    vec3 from = vec3(0.0, 0.0, -ahead);
    float a = dot(d.xz, d.xz), b = dot(from.xz, d.xz), q = dot(from.xz, from.xz) - 9.0;
    float t = (-b + sqrt(b * b - a * q)) / a;
    vec3 p = from + d * t;
    if (p.y < -1.6) {
      p = from + d * (-1.6 / d.y);
      c = vec3(0.30) + 0.12 * Detail(p.xz * 3.0);
    } else if (p.y > 1.5) {
      c = vec3(0.35, 0.5, 0.8);
    } else {
      float turn = atan(p.x, -p.z) * 16.0 / 6.2831853;
      c = mod(floor(turn), 2.0) < 1.0 ? vec3(0.55, 0.5, 0.45) : vec3(0.2 + 0.7 * Detail(vec2(turn * 6.0, p.y * 5.0)));
    }
  }
  c += 0.03 * (Hash(floor(gl_FragCoord.xy / 4.0) + grain) - 0.5);
  color = vec4(c * c, 1.0);   // to linear
})";

struct State { float spin = 0, walk = 0, yaw = 0, hand_x = -0.3f; bool hand = true, panel = false; };
struct Move { const char* name; float spin, walk, yaw, hand; bool panel; int still_from; };   // per frame of the PC

GLuint fbo, room;
nlw::PictureView View(const State& s) {
  nlw::PictureView v;
  v.q[1] = std::sin(s.yaw / 2);
  v.q[3] = std::cos(s.yaw / 2);
  std::copy(kTan, kTan + 4, v.tan);
  return v;
}

void Draw(GLuint to, const State& s) {
  glBindFramebuffer(GL_FRAMEBUFFER, fbo);
  glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, to, 0);
  glViewport(0, 0, kSize, kSize);
  glUseProgram(room);
  auto at = [](const char* n) { return glGetUniformLocation(room, n); };
  glUniform4fv(at("tan4"), 1, kTan);
  glUniformMatrix3fv(at("head"), 1, GL_FALSE, nlw::Rotation(View(s).q, false).data());
  glUniform1f(at("spin"), s.spin);
  glUniform1f(at("ahead"), s.walk);
  glUniform3f(at("hand"), s.hand_x, -0.35f, s.hand ? 0.16f : 0.0f);
  glUniform3f(at("panel"), 0.35f, 0.25f, s.panel ? 1 : 0);
  static float grain = 0;
  glUniform1f(at("grain"), grain += 1.37f);
  glDrawArrays(GL_TRIANGLES, 0, 3);
}

// Where the point of the room seen at NDC x, y in `a` is in `b`, the head of `a` kept (the runtime turns it).
void Follow(const State& a, const State& b, float x, float y, float* ox, float* oy) {
  const nlw::Mat3 head = nlw::Rotation(View(a).q, false), back = nlw::Rotation(View(a).q, true);
  auto turn = [](const nlw::Mat3& m, const float v[3], float o[3]) { for (int r = 0; r < 3; r++) o[r] = m[r] * v[0] + m[3 + r] * v[1] + m[6 + r] * v[2]; };
  const float e[3] = {kTan[0] + (kTan[1] - kTan[0]) * (x + 1) / 2, kTan[3] + (kTan[2] - kTan[3]) * (y + 1) / 2, -1};
  float d[3], w[3];
  turn(head, e, d);
  float s = std::sin(a.spin), k = std::cos(a.spin);
  w[0] = k * d[0] - s * d[2]; w[1] = d[1]; w[2] = s * d[0] + k * d[2];
  const float qa = w[0] * w[0] + w[2] * w[2], qb = -a.walk * w[2], qc = a.walk * a.walk - 9;
  float t = (-qb + std::sqrt(qb * qb - qa * qc)) / qa;
  if (w[1] * t < -1.6f) t = -1.6f / w[1];
  const float p[3] = {w[0] * t, w[1] * t, w[2] * t - a.walk + b.walk};   // from the eye in b
  s = std::sin(-b.spin); k = std::cos(-b.spin);
  const float g[3] = {k * p[0] - s * p[2], p[1], s * p[0] + k * p[2]};
  float c[3];
  turn(back, g, c);
  *ox = 2 * (c[0] / -c[2] - kTan[0]) / (kTan[1] - kTan[0]) - 1;
  *oy = 2 * (c[1] / -c[2] - kTan[3]) / (kTan[2] - kTan[3]) - 1;
}

State Step(const Move& m, float frames) {
  State s;
  const float f = m.still_from ? std::min(frames, float(m.still_from)) : frames;
  s.spin = 0.4f + m.spin * kDeg * f;
  s.walk = m.walk * f;
  s.yaw = m.yaw * kDeg * f;
  s.hand_x = -0.3f + m.hand * f;
  s.panel = m.panel;
  return s;
}

}  // namespace

int main(int argc, char** argv) {
  EGLDisplay dpy = eglGetDisplay(EGL_DEFAULT_DISPLAY);
  eglInitialize(dpy, nullptr, nullptr);
  const EGLint ca[] = {EGL_RENDERABLE_TYPE, EGL_OPENGL_ES3_BIT, EGL_SURFACE_TYPE, EGL_PBUFFER_BIT, EGL_NONE};
  const EGLint pa[] = {EGL_WIDTH, 16, EGL_HEIGHT, 16, EGL_NONE}, xa[] = {EGL_CONTEXT_CLIENT_VERSION, 3, EGL_NONE};
  EGLConfig config;
  EGLint n = 0;
  eglChooseConfig(dpy, ca, &config, 1, &n);
  EGLSurface surface = eglCreatePbufferSurface(dpy, config, pa);
  eglMakeCurrent(dpy, surface, surface, eglCreateContext(dpy, config, nullptr, xa));
  room = Program(kRoomFs);
  glGenFramebuffers(1, &fbo);
  GLuint vao;
  glGenVertexArrays(1, &vao);
  const GLuint picture = Texture(GL_SRGB8_ALPHA8, kSize, kSize);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);

  const Move moves[] = {{"nothing moves", 0, 0, 0, 0, false, 0},
                        {"hand only", 0, 0, 0, 0.02f, false, 0},
                        {"head turns, 100 deg/s", 0, 0, 2.2f, 0, false, 0},
                        {"stick, 45 deg/s", 1, 0, 0, 0, false, 0},
                        {"stick, 100 deg/s", 2.2f, 0, 0, 0, false, 0},
                        {"stick, 200 deg/s", 4.4f, 0, 0, 0, false, 0},
                        {"stick 100 and a moving hand", 2.2f, 0, 0, 0.02f, false, 0},
                        {"stick 100, head 45", 2.2f, 0, 1, 0, false, 0},
                        {"stick 100 behind a menu", 2.2f, 0, 0, 0, true, 0},
                        {"stick 100, just stopped", 2.2f, 0, 0, 0, false, 5},
                        {"walk, 2 m/s", 0, 0.044f, 0, 0, false, 0},
                        {"walk and stick 100", 2.2f, 0.044f, 0, 0, false, 0},
                        {"snap turn, 45 deg", 45, 0, 0, 0, false, 0}};
  std::printf("%s\nerror of the made picture in pixels of %d: room mean / 95 %% / worst / ripple; hand mean; menu mean\n",
              glGetString(GL_RENDERER), kSize);
  for (const Move& m : moves) {
    SpaceWarp warp;
    warp.SetOwn(true);
    if (!warp.FindMotionEstimation()) { std::printf("no motion estimation\n"); return 1; }
    const int last = 6;
    for (int f = 0; f <= last; f++) {
      const State s = Step(m, float(f));
      glBindVertexArray(vao);
      Draw(picture, s);
      warp.Update(XR_NULL_HANDLE, 0, picture, View(s), 1'000'000'000 + f * kFrame, kFrame);
    }
    const GLuint tex = warp.Moves(0);
    if (!tex) { std::printf("%-28s no motion\n", m.name); continue; }
    glBindFramebuffer(GL_FRAMEBUFFER, fbo);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, tex, 0);
    constexpr int kN = 80;   // SpaceWarp's blocks per side
    std::vector<float> got(kN * kN * 4);
    glReadPixels(0, 0, kN, kN, GL_RGBA, GL_FLOAT, got.data());
    if (GLenum e = glGetError()) { std::printf("OpenGL error 0x%x\n", e); return 1; }
    const State now = Step(m, last), half = Step(m, last + 0.5f);
    std::vector<float> room_err, ex(kN * kN, NAN), ey(kN * kN, NAN);
    double hand = 0, menu = 0;
    int hands = 0, menus = 0;
    for (int j = 2; j < kN - 2; j++)
      for (int i = 2; i < kN - 2; i++) {
        const float x = 2 * (i + 0.5f) / kN - 1, y = 2 * (j + 0.5f) / kN - 1;
        const float gx = got[(j * kN + i) * 4] * 0.5f, gy = got[(j * kN + i) * 4 + 1] * 0.5f;
        const float hd = std::hypot(x - now.hand_x, y + 0.35f);
        const bool in_menu = m.panel && std::fabs(x) < 0.37f && std::fabs(y) < 0.27f;
        float tx, ty;
        if (in_menu) { tx = ty = 0; }
        else if (hd < 0.16f) {   // it goes with the head: seen from where the head was, it moves
          const nlw::Mat3 t = nlw::PreviousFromCurrent(View(half), View(now));
          const float hx = x + half.hand_x - now.hand_x, z = t[2] * hx + t[5] * y + t[8];
          tx = (t[0] * hx + t[3] * y + t[6]) / z - x;
          ty = (t[1] * hx + t[4] * y + t[7]) / z - y;
        }
        else { Follow(now, half, x, y, &tx, &ty); tx -= x; ty -= y; }
        const float dx = (gx - tx) * kSize / 2, dy = (gy - ty) * kSize / 2, err = std::hypot(dx, dy);
        if (in_menu) { if (std::fabs(x) < 0.33f && std::fabs(y) < 0.23f) menu += err, menus++; continue; }
        if (hd < 0.13f) { hand += err; hands++; continue; }
        if (hd < 0.2f) continue;   // its edge belongs to neither
        room_err.push_back(err);
        ex[j * kN + i] = dx; ey[j * kN + i] = dy;
      }
    double ripple = 0; int pairs = 0;   // how much the error changes from a point of the grid to the next
    for (int j = 0; j < kN; j++)
      for (int i = 0; i + 1 < kN; i++) {
        const float d = std::hypot(ex[j * kN + i + 1] - ex[j * kN + i], ey[j * kN + i + 1] - ey[j * kN + i]);
        if (std::isfinite(d)) ripple += d, pairs++;
      }
    std::sort(room_err.begin(), room_err.end());
    double sum = 0;
    for (float e : room_err) sum += e;
    std::printf("%-28s %6.2f / %6.2f / %6.2f / %5.2f   %6.2f   %6.2f\n", m.name, sum / room_err.size(), room_err[room_err.size() * 95 / 100],
                room_err.back(), ripple / pairs, hands ? hand / hands : 0, menus ? menu / menus : 0);
  }
  // Its cost: both eyes, as the app asks for it.
  SpaceWarp warp;
  warp.SetOwn(true);
  warp.FindMotionEstimation();
  const int rounds = argc > 1 ? std::atoi(argv[1]) : 150;
  double ms = 0;
  for (int f = 0; f < rounds; f++) {
    const State s = Step(moves[4], float(f));
    glBindVertexArray(vao);
    Draw(picture, s);
    glFinish();
    timespec a, b;
    clock_gettime(CLOCK_MONOTONIC, &a);
    warp.Update(XR_NULL_HANDLE, 0, picture, View(s), 1'000'000'000 + f * kFrame, kFrame);
    glFinish();
    clock_gettime(CLOCK_MONOTONIC, &b);
    if (f >= rounds / 2) ms += (b.tv_sec - a.tv_sec) * 1e3 + (b.tv_nsec - a.tv_nsec) / 1e6;
  }
  std::printf("one eye: %.2f ms (GPU at its clocks of the moment)\n", ms / (rounds - rounds / 2));
  // The runtime's: both eyes with each picture. The same picture in both, so their vectors should be the same.
  SpaceWarp given;
  given.SetSize(368, 400);
  given.SetOwn(false);
  given.FindMotionEstimation();
  ms = 0;
  double apart = 0;
  for (int f = 0; f < rounds; f++) {
    const State s = Step(moves[7], float(f));
    glBindVertexArray(vao);
    Draw(picture, s);
    glFinish();
    timespec a, b;
    clock_gettime(CLOCK_MONOTONIC, &a);
    for (int e = 0; e < 2; e++) given.Update(XR_NULL_HANDLE, e, picture, View(s), 1'000'000'000 + f * kFrame, kFrame);
    glFinish();
    clock_gettime(CLOCK_MONOTONIC, &b);
    if (f < rounds / 2) continue;
    ms += (b.tv_sec - a.tv_sec) * 1e3 + (b.tv_nsec - a.tv_nsec) / 1e6;
    if (f < rounds - 2) continue;
    std::vector<float> v[2];
    for (int e = 0; e < 2; e++) {
      const XrCompositionLayerSpaceWarpInfoFB* info = given.Info(e, false);
      if (!info) { std::printf("runtime's warp: refused\n"); return 1; }
      v[e].resize(368 * 400 * 4);
      glBindFramebuffer(GL_FRAMEBUFFER, fbo);
      glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D,
                             GLuint(reinterpret_cast<uintptr_t>(info->motionVectorSubImage.swapchain)), 0);
      glReadPixels(0, 0, 368, 400, GL_RGBA, GL_FLOAT, v[e].data());
    }
    std::vector<float> d;
    for (size_t i = 0; i < v[0].size(); i += 4) d.push_back(std::hypot(v[0][i] - v[1][i], v[0][i + 1] - v[1][i + 1]) * kSize / 2);
    std::sort(d.begin(), d.end());
    apart = std::max(apart, double(d[d.size() * 95 / 100]));
  }
  std::printf("runtime's warp, both eyes: %.2f ms; their vectors differ by %.2f px at most in 95 %% of the picture\n", ms / (rounds - rounds / 2), apart);
}
