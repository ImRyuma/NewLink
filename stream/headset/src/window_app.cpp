// The NewLink headset app's floating window in the PICO home: the PC list, the home screen (SteamVR or the desktop)
// and the PC's desktop itself, drawn with OpenGL ES into the window. The PICO system's controllers and ray point at it
// like at any Android window: their clicks and moves arrive as touch and hover events, which become the panel's
// clicks or, over the desktop, the PC's mouse (nlp::Pointer).
// SPDX-License-Identifier: GPL-3.0-or-later
#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <GLES3/gl3.h>
#include <GLES2/gl2ext.h>  // after gl3.h, which defines the GL types
#include <android/hardware_buffer.h>
#include <android/log.h>
#include <android/native_window.h>
#include <jni.h>
#include <media/NdkImage.h>
#include <sys/system_properties.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <mutex>
#include <string>
#include <vector>

#include "audio.h"
#include "decoder.h"
#include "net.h"
#include "panel.h"
#include "links.h"
#include "shared.h"
#include "telemetry.h"
#include "wifi_lock.h"

#define LOGI(...) __android_log_print(ANDROID_LOG_INFO, "NewLink", __VA_ARGS__)
#define LOGE(...) __android_log_print(ANDROID_LOG_ERROR, "NewLink", __VA_ARGS__)

// ------------------------------------------------------------------ shared by both activities

Control& SharedControl() {
  static Control c;
  return c;
}

std::atomic<bool>& DesktopBackToWindow() {
  static std::atomic<bool> back{false};
  return back;
}

bool VrHome() {
  static const bool on = [] {
    char p[PROP_VALUE_MAX] = "";
    if (__system_property_get("debug.newlink.vr_home", p) > 0) return p[0] == '1';
    __system_property_get("ro.product.manufacturer", p);
    return strcasecmp(p, "HTC") == 0;
  }();
  return on;
}

void StartSharedControl(const std::string& files_dir, const std::string& headset_name) {
  static std::once_flag once;
  std::call_once(once, [&] { SharedControl().Start(files_dir, headset_name); });
}

void BasicCapabilities(nlc::Capabilities* c) {
  *c = nlc::Capabilities{};
  c->version = 1;
  c->app_version_code = kAppVersionCode;
  std::snprintf(c->app_version, sizeof c->app_version, "%s", kAppVersionName);
  char prop[PROP_VALUE_MAX] = {};
  __system_property_get("ro.product.manufacturer", prop);
  std::snprintf(c->manufacturer, sizeof c->manufacturer, "%s", prop);
  prop[0] = 0;
  __system_property_get("ro.product.model", prop);
  std::snprintf(c->model, sizeof c->model, "%s", prop);
  c->codecs = kDecoderCodecs;
  c->features = kAppFeatures;
}

bool LoadCapabilities(const std::string& files_dir, nlc::Capabilities* c) {
  FILE* f = std::fopen((files_dir + "/capabilities.bin").c_str(), "rb");
  if (!f) return false;
  nlc::Capabilities r{};
  bool ok = std::fread(&r, 1, sizeof r, f) == sizeof r && r.version == 1;
  std::fclose(f);
  if (!ok) return false;
  // The app's own part is this build's, whatever build saved the file.
  r.app_version_code = kAppVersionCode;
  std::snprintf(r.app_version, sizeof r.app_version, "%s", kAppVersionName);
  r.codecs = kDecoderCodecs;
  // Super resolution depends on the runtime: kept as the immersive activity saved it.
  r.features = (r.features & (0xFFFFFFFFull | nlc::kFeatSuperResolution)) | kAppFeatures;
  *c = r;
  return true;
}

void SaveCapabilities(const std::string& files_dir, const nlc::Capabilities& c) {
  std::string tmp = files_dir + "/capabilities.tmp";
  FILE* f = std::fopen(tmp.c_str(), "wb");
  if (!f) return;
  bool ok = std::fwrite(&c, 1, sizeof c, f) == sizeof c;
  std::fclose(f);
  if (ok) std::rename(tmp.c_str(), (files_dir + "/capabilities.bin").c_str());
}

bool HasPermission(JNIEnv* env, jobject activity, const char* name) {
  jclass cls = env->GetObjectClass(activity);
  jmethodID check = env->GetMethodID(cls, "checkSelfPermission", "(Ljava/lang/String;)I");
  jstring p = env->NewStringUTF(name);
  bool ok = check && env->CallIntMethod(activity, check, p) == 0;  // PackageManager.PERMISSION_GRANTED
  env->DeleteLocalRef(p);
  env->DeleteLocalRef(cls);
  if (env->ExceptionCheck()) env->ExceptionClear();
  return ok;
}

void RequestPermissions(JNIEnv* env, jobject activity, std::initializer_list<const char*> names) {
  std::vector<const char*> missing;
  for (const char* n : names)
    if (!HasPermission(env, activity, n)) missing.push_back(n);
  if (missing.empty()) return;
  jclass cls = env->GetObjectClass(activity);
  // StreamActivity asks for them one request after the other; the window, a plain NativeActivity, only ever makes one.
  jmethodID queue = env->GetMethodID(cls, "queuePermissions", "([Ljava/lang/String;)V");
  if (env->ExceptionCheck()) env->ExceptionClear();
  jmethodID req = env->GetMethodID(cls, "requestPermissions", "([Ljava/lang/String;I)V");
  jclass str = env->FindClass("java/lang/String");
  jobjectArray arr = env->NewObjectArray(jsize(missing.size()), str, nullptr);
  for (size_t i = 0; i < missing.size(); i++) {
    jstring p = env->NewStringUTF(missing[i]);
    env->SetObjectArrayElement(arr, jsize(i), p);
    env->DeleteLocalRef(p);
    LOGI("asking for %s", missing[i]);
  }
  if (queue) env->CallVoidMethod(activity, queue, arr);
  else if (req) env->CallVoidMethod(activity, req, arr, 1);
  if (env->ExceptionCheck()) env->ExceptionClear();
  env->DeleteLocalRef(arr);
  env->DeleteLocalRef(str);
  env->DeleteLocalRef(cls);
}

void FollowUpdate(JNIEnv* env, jobject activity, const Control::Snapshot& s, bool asked) {
  Control& c = SharedControl();
  if (asked) {
    if (links::MayInstall(env, activity)) c.StartUpdate();
    else c.SetUpdateState(kUpdateNotAllowed);   // Android's setting for it was opened
  } else if (s.update == kUpdateReady) {
    c.SetUpdateState(kUpdateInstalling);
    links::InstallUpdate(env, activity, c.UpdatePath());
  } else if (s.update == kUpdateInstalling) {
    const int state = links::InstallState();
    if (state != kUpdateInstalling) c.SetUpdateState(state);
  }
}

bool StartMicToPc(Microphone& mic, Net& net, uint32_t* seq, const std::atomic<bool>* muted, bool voice) {
  return mic.Start([&net, seq, muted](const int16_t* pcm, size_t frames) {
    std::vector<uint8_t> m(sizeof(nlp::AudioHeader) + frames * 2);
    nlp::AudioHeader h{(*seq)++, 1, uint16_t(frames)};
    std::memcpy(m.data(), &h, sizeof h);
    // Muted in the menu: silence keeps the PC's playback steady instead of a gap.
    if (!muted || !*muted) std::memcpy(m.data() + sizeof h, pcm, frames * 2);
    net.Send(nlp::kMicrophone, m.data(), m.size());
  }, voice);
}

// ------------------------------------------------------------------ the window

namespace {

int64_t NowNs() {
  timespec ts;
  clock_gettime(CLOCK_MONOTONIC, &ts);
  return int64_t(ts.tv_sec) * 1000000000 + ts.tv_nsec;
}

// The PC's screen, letterboxed into a viewport. The window surface is sRGB: the decoded values are sRGB-encoded,
// decode them to linear and the GPU re-encodes.
const char* kVideoVs = R"(#version 300 es
out vec2 uv;
void main() {
  vec2 p = vec2(float((gl_VertexID << 1) & 2), float(gl_VertexID & 2));
  uv = vec2(p.x, 1.0 - p.y);   // picture row 0 is the top, GL's y = 0 is the bottom
  gl_Position = vec4(p * 2.0 - 1.0, 0.0, 1.0);
})";
const char* kVideoFs = R"(#version 300 es
#extension GL_OES_EGL_image_external_essl3 : require
precision mediump float;
uniform samplerExternalOES tex;
uniform vec3 corner;   // viewport size and corner radius, pixels
in vec2 uv;
out vec4 color;
void main() {
  vec3 c = texture(tex, uv).rgb;
  // Rounded corners, see-through outside (premultiplied, written as is).
  vec2 q = abs(uv - 0.5) * corner.xy - (corner.xy * 0.5 - corner.z);
  float a = clamp(corner.z + 0.5 - length(max(q, 0.0)), 0.0, 1.0);
  color = vec4(mix(c / 12.92, pow((c + 0.055) / 1.055, vec3(2.4)), step(0.04045, c)) * a, a);
})";

GLuint Compile(GLenum type, const char* src) {
  GLuint s = glCreateShader(type);
  glShaderSource(s, 1, &src, nullptr);
  glCompileShader(s);
  GLint ok = 0;
  glGetShaderiv(s, GL_COMPILE_STATUS, &ok);
  if (!ok) {
    char log[512] = "";
    glGetShaderInfoLog(s, sizeof log, nullptr, log);
    LOGE("window shader: %s", log);
  }
  return s;
}

class WindowApp {
 public:
  explicit WindowApp(android_app* a) : app_(a) {}
  void Run();

 private:
  static void OnCmd(android_app* a, int32_t cmd);
  static int32_t OnInput(android_app* a, AInputEvent* e);
  bool InitEgl();
  void MakeSurface();
  void DestroySurface();
  void Frame();
  void StartStreamActivity();
  void StartDesktop();
  void StopDesktop(bool close_on_pc = true);
  void ApplyConfig();
  void UpdateVideo();
  void UpdateMicrophone();
  void OnMessage(uint8_t type, const uint8_t* data, size_t size);
  void SendPointer(float x, float y, uint32_t buttons, int32_t wheel, int32_t hwheel);
  void SendTelemetry();
  bool InVideo(float x, float y, float* u, float* v) const;
  // Where the panel goes, in window pixels (y down), keeping its proportions: PICO opens the window at its own size
  // (16:9), whatever the manifest asks. Home screen: centred, the margins see-through; desktop mode: full
  // width, at the bottom (its bar under the PC's screen).
  void PanelRect(float* x, float* y, float* w, float* h) const {
    const float aspect = float(Panel::kWidth) / Panel::kHeight;
    if (desktop_on_) {
      *w = float(width_);
      *h = std::min(float(height_), *w / aspect);
      *x = 0;
      *y = float(height_) - *h;
    } else {
      *w = std::min(float(width_), float(height_) * aspect);
      *h = *w / aspect;
      *x = (float(width_) - *w) / 2;
      *y = (float(height_) - *h) / 2;
    }
  }
  float BarHeight() const {
    float x, y, w, h;
    PanelRect(&x, &y, &w, &h);
    return h * float(panel_.DesktopStrip()) / Panel::kHeight;
  }
  void SetOrientation(int orientation);
  // ActivityInfo.SCREEN_ORIENTATION_* asked last. The window opens in landscape: asking for it at start blocked the
  // first frame (setRequestedOrientation waited up to 20 s in PICO's home, until the pointer reached the window).
  int orientation_ = 0;

  android_app* app_;
  JNIEnv* env_ = nullptr;
  std::string files_, device_name_;
  uint64_t features_ = 0;   // nlc::Feature, as the VR view last saw them
  MenuSettings menu_settings_;
  // EGL
  EGLDisplay display_ = EGL_NO_DISPLAY;
  EGLConfig config_ = nullptr;
  EGLContext context_ = EGL_NO_CONTEXT;
  EGLSurface surface_ = EGL_NO_SURFACE;
  bool srgb_ = false;
  int width_ = 0, height_ = 0;
  PFNEGLGETNATIVECLIENTBUFFERANDROIDPROC eglGetNativeClientBufferANDROID_ = nullptr;
  PFNEGLCREATEIMAGEKHRPROC eglCreateImageKHR_ = nullptr;
  PFNEGLDESTROYIMAGEKHRPROC eglDestroyImageKHR_ = nullptr;
  PFNGLEGLIMAGETARGETTEXTURE2DOESPROC glEGLImageTargetTexture2DOES_ = nullptr;
  GLuint video_program_ = 0, video_tex_ = 0, vao_ = 0;
  bool gl_ok_ = false, panel_ok_ = false, usb_sharing_ = false, visible_ = false;
  Panel panel_;
  DeviceTelemetry device_;
  nlw::WifiLock wifi_lock_;   // low-latency Wi-Fi while the desktop streams (wifi_lock.h)
  // Pointer over the window (the system's ray): position in window pixels, -1 when away.
  float hover_x_ = -1, hover_y_ = -1;
  int32_t swipe_dev_ = 0;   // the thumbstick swipe going on (its device), 0 none
  float swipe_x_ = 0, swipe_y_ = 0, swipe_u_ = 0, swipe_v_ = 0;
  bool swipe_in_ = false;   // the swipe started over the PC's screen
  bool click_ = false;
  // Desktop
  bool desktop_on_ = false, desktop_asked_ = false, was_connected_ = false;
  Net net_;
  Decoder decoder_;
  std::mutex dec_mu_, cfg_mu_;
  bool cfg_pending_ = false;
  nlp::StreamConfig cfg_{}, pending_cfg_{};
  std::atomic<bool> video_ready_{false};
  nlp::DesktopInfo info_{};
  AudioOut audio_;
  bool audio_on_ = false;
  Microphone mic_;   // to the PC while it asks (UpdateMicrophone)
  uint32_t mic_seq_ = 0;
  int64_t mic_tried_ns_ = 0;
  bool mic_permission_asked_ = false;
  AImage* image_ = nullptr;
  EGLImageKHR egl_image_ = EGL_NO_IMAGE_KHR;
  AImage* old_image_ = nullptr;           // the previous picture, given back one frame later (the GPU may still read it)
  EGLImageKHR old_egl_image_ = EGL_NO_IMAGE_KHR;
  uint32_t buttons_ = 0;
  std::atomic<uint32_t> frames_received_{0};
  uint32_t frames_shown_ = 0;
  // Start-up timing (ms since Run), logged once: the window's surface, the panel, the first panel frame.
  int64_t started_ns_ = 0;
  bool first_frame_logged_ = false;
  int Ms() const { return int((NowNs() - started_ns_) / 1000000); }
  int64_t last_telemetry_ns_ = 0;
};

void WindowApp::OnCmd(android_app* a, int32_t cmd) {
  auto* w = static_cast<WindowApp*>(a->userData);
  switch (cmd) {
    case APP_CMD_INIT_WINDOW: LOGI("window: +%d ms: surface given", w->Ms()); w->MakeSurface(); break;
    case APP_CMD_TERM_WINDOW: LOGI("window: +%d ms: surface taken back", w->Ms()); w->DestroySurface(); break;
    case APP_CMD_RESUME: LOGI("window: +%d ms: resumed", w->Ms()); w->visible_ = true; break;
    case APP_CMD_PAUSE: LOGI("window: +%d ms: paused", w->Ms()); w->visible_ = false; break;
    case APP_CMD_GAINED_FOCUS: LOGI("window: +%d ms: focus", w->Ms()); break;
    case APP_CMD_WINDOW_RESIZED: LOGI("window: +%d ms: resized", w->Ms()); break;
    case APP_CMD_WINDOW_REDRAW_NEEDED: LOGI("window: +%d ms: redraw needed", w->Ms()); break;
    case APP_CMD_CONTENT_RECT_CHANGED: LOGI("window: +%d ms: content rect changed", w->Ms()); break;
    default: break;
  }
}

bool WindowApp::InitEgl() {
  display_ = eglGetDisplay(EGL_DEFAULT_DISPLAY);
  if (!eglInitialize(display_, nullptr, nullptr)) return false;
  const EGLint attrs[] = {EGL_RENDERABLE_TYPE, EGL_OPENGL_ES3_BIT_KHR, EGL_SURFACE_TYPE, EGL_WINDOW_BIT, EGL_RED_SIZE, 8,
                          EGL_GREEN_SIZE, 8, EGL_BLUE_SIZE, 8, EGL_ALPHA_SIZE, 8, EGL_NONE};
  EGLint n = 0;
  if (!eglChooseConfig(display_, attrs, &config_, 1, &n) || n < 1) return false;
  const EGLint ctx_attrs[] = {EGL_CONTEXT_CLIENT_VERSION, 3, EGL_NONE};
  context_ = eglCreateContext(display_, config_, EGL_NO_CONTEXT, ctx_attrs);
  if (context_ == EGL_NO_CONTEXT) return false;
  const char* ext = eglQueryString(display_, EGL_EXTENSIONS);
  srgb_ = ext && std::strstr(ext, "EGL_KHR_gl_colorspace");
  eglGetNativeClientBufferANDROID_ =
      reinterpret_cast<PFNEGLGETNATIVECLIENTBUFFERANDROIDPROC>(eglGetProcAddress("eglGetNativeClientBufferANDROID"));
  eglCreateImageKHR_ = reinterpret_cast<PFNEGLCREATEIMAGEKHRPROC>(eglGetProcAddress("eglCreateImageKHR"));
  eglDestroyImageKHR_ = reinterpret_cast<PFNEGLDESTROYIMAGEKHRPROC>(eglGetProcAddress("eglDestroyImageKHR"));
  glEGLImageTargetTexture2DOES_ =
      reinterpret_cast<PFNGLEGLIMAGETARGETTEXTURE2DOESPROC>(eglGetProcAddress("glEGLImageTargetTexture2DOES"));
  return eglGetNativeClientBufferANDROID_ && eglCreateImageKHR_ && eglDestroyImageKHR_ && glEGLImageTargetTexture2DOES_;
}

// The GL objects are made with the first surface (a context needs one made current); the panel draws with JNI on
// this thread.
void WindowApp::MakeSurface() {
  if (!app_->window || display_ == EGL_NO_DISPLAY) return;
  DestroySurface();
  const EGLint srgb_attrs[] = {EGL_GL_COLORSPACE_KHR, EGL_GL_COLORSPACE_SRGB_KHR, EGL_NONE};
  // With alpha (and the manifest's translucent theme): the panel's rounded corners show what is behind the window.
  ANativeWindow_setBuffersGeometry(app_->window, 0, 0, WINDOW_FORMAT_RGBA_8888);
  surface_ = eglCreateWindowSurface(display_, config_, app_->window, srgb_ ? srgb_attrs : nullptr);
  if (surface_ == EGL_NO_SURFACE) { LOGE("window: no EGL surface"); return; }
  eglMakeCurrent(display_, surface_, surface_, context_);
  // Shown at once, empty, before the panel's first layout (fonts take a moment the first time).
  glClearColor(0, 0, 0, 0);
  glClear(GL_COLOR_BUFFER_BIT);
  eglSwapBuffers(display_, surface_);
  if (!gl_ok_) {
    video_program_ = glCreateProgram();
    glAttachShader(video_program_, Compile(GL_VERTEX_SHADER, kVideoVs));
    glAttachShader(video_program_, Compile(GL_FRAGMENT_SHADER, kVideoFs));
    glLinkProgram(video_program_);
    glGenTextures(1, &video_tex_);
    glGenVertexArrays(1, &vao_);
    const int t0 = Ms();
    panel_ok_ = panel_.Init(env_, app_->activity->clazz);
    LOGI("window: +%d ms: panel ready (%d ms)", Ms(), Ms() - t0);
    panel_.set_cursor(false);   // the system draws its own pointer
    gl_ok_ = true;
  }
}

void WindowApp::DestroySurface() {
  if (surface_ == EGL_NO_SURFACE) return;
  eglMakeCurrent(display_, EGL_NO_SURFACE, EGL_NO_SURFACE, context_);
  eglDestroySurface(display_, surface_);
  surface_ = EGL_NO_SURFACE;
}

// The window, in window pixels (y down): the panel's layout (Panel::kWidth x kHeight) over the whole window on the home
// screen; in desktop mode the PC's screen above, letterboxed, and the panel's bar under it.
bool WindowApp::InVideo(float x, float y, float* u, float* v) const {
  if (!desktop_on_ || !cfg_.width || width_ <= 0 || height_ <= 0) return false;
  const float aw = float(width_), ah = float(height_) - BarHeight();
  const float s = std::min(aw / float(cfg_.width), ah / float(cfg_.height));
  const float vw = float(cfg_.width) * s, vh = float(cfg_.height) * s;
  const float x0 = (aw - vw) / 2, y0 = (ah - vh) / 2;
  *u = (x - x0) / vw;
  *v = (y - y0) / vh;
  return *u >= 0 && *u <= 1 && *v >= 0 && *v <= 1;
}

int32_t WindowApp::OnInput(android_app* a, AInputEvent* e) {
  auto* w = static_cast<WindowApp*>(a->userData);
  if (AInputEvent_getType(e) != AINPUT_EVENT_TYPE_MOTION) return 0;
  const int32_t action = AMotionEvent_getAction(e) & AMOTION_EVENT_ACTION_MASK;
  // Not over the keyboard: where the presses are tells what is typed.
  if (!w->panel_.keyboard() && (action == AMOTION_EVENT_ACTION_DOWN || action == AMOTION_EVENT_ACTION_UP))
    LOGI("window: %s at %.0f, %.0f", action == AMOTION_EVENT_ACTION_DOWN ? "press" : "release", AMotionEvent_getX(e, 0), AMotionEvent_getY(e, 0));
  const float x = AMotionEvent_getX(e, 0), y = AMotionEvent_getY(e, 0);
  // PICO's home turns the thumbstick into a touch swipe (press, moves, release) from a device of its own, which the PC
  // took for a drag that selects: it becomes the mouse wheel at the ray's place, as in the VR view.
  // shortcut: the swipe is known by PICO's device id for it (10003 on firmware 5.13; the rays are 100001 and 100002,
  // and it hovers like them); another id leaves the swipe a drag, as before. Ask the system if it ever changes.
  constexpr int32_t kPicoSwipeDevice = 10003;
  const int32_t dev = AInputEvent_getDeviceId(e);
  if (dev == kPicoSwipeDevice && action == AMOTION_EVENT_ACTION_DOWN) {
    w->swipe_dev_ = dev, w->swipe_x_ = x, w->swipe_y_ = y;
    w->swipe_in_ = w->InVideo(x, y, &w->swipe_u_, &w->swipe_v_);   // it starts where the ray points
    return 1;
  }
  if (dev == kPicoSwipeDevice && !w->swipe_dev_) return 1;   // its hovering: the ray's place stays the pointer
  if (w->swipe_dev_ && dev == w->swipe_dev_) {
    if (action == AMOTION_EVENT_ACTION_UP || action == AMOTION_EVENT_ACTION_CANCEL) {
      w->swipe_dev_ = 0;
    } else if (w->swipe_in_) {
      constexpr float kWheelPerPixel = 1.2f;   // a notch (120) for 100 pixels of swipe
      const int32_t wheel = int32_t((y - w->swipe_y_) * kWheelPerPixel), hwheel = int32_t((w->swipe_x_ - x) * kWheelPerPixel);
      if (wheel || hwheel) {
        w->SendPointer(w->swipe_u_, w->swipe_v_, w->buttons_, wheel, hwheel);
        w->swipe_y_ += wheel / kWheelPerPixel, w->swipe_x_ -= hwheel / kWheelPerPixel;
      }
    }
    return 1;
  }
  float u = -1, v = -1;
  const bool video = w->InVideo(x, y, &u, &v);
  if (action == AMOTION_EVENT_ACTION_HOVER_EXIT) {
    w->hover_x_ = w->hover_y_ = -1;
    if (w->desktop_on_) w->SendPointer(-1, -1, w->buttons_, 0, 0);
    return 1;
  }
  w->hover_x_ = x;
  w->hover_y_ = y;
  if (video) {
    uint32_t b = w->buttons_;
    const int32_t state = AMotionEvent_getButtonState(e);
    if (action == AMOTION_EVENT_ACTION_DOWN)
      b = (state & AMOTION_EVENT_BUTTON_SECONDARY) ? nlp::kPointerRight
          : (state & AMOTION_EVENT_BUTTON_TERTIARY) ? nlp::kPointerMiddle : nlp::kPointerLeft;
    else if (action == AMOTION_EVENT_ACTION_UP || action == AMOTION_EVENT_ACTION_CANCEL) b = 0;
    int32_t wheel = 0, hwheel = 0;
    if (action == AMOTION_EVENT_ACTION_SCROLL) {
      wheel = int32_t(AMotionEvent_getAxisValue(e, AMOTION_EVENT_AXIS_VSCROLL, 0) * 120);
      hwheel = int32_t(AMotionEvent_getAxisValue(e, AMOTION_EVENT_AXIS_HSCROLL, 0) * 120);
    }
    w->SendPointer(u, v, b, wheel, hwheel);
    return 1;
  }
  if (w->buttons_) w->SendPointer(-1, -1, 0, 0, 0);   // released outside the screen
  if (action == AMOTION_EVENT_ACTION_DOWN) w->click_ = true;   // the panel: a press clicks, like a touch
  return 1;
}

void WindowApp::SendPointer(float u, float v, uint32_t buttons, int32_t wheel, int32_t hwheel) {
  buttons_ = buttons;
  if (!net_.connected()) return;
  nlp::Pointer p{u, v, buttons, wheel, hwheel};
  net_.Send(nlp::kPointer, &p, sizeof p);
}

void WindowApp::StartStreamActivity() {
  JNIEnv* e = env_;
  jobject act = app_->activity->clazz;
  jclass ic = e->FindClass("android/content/Intent");
  jobject intent = e->NewObject(ic, e->GetMethodID(ic, "<init>", "()V"));
  jclass ac = e->GetObjectClass(act);
  jstring pkg = static_cast<jstring>(e->CallObjectMethod(act, e->GetMethodID(ac, "getPackageName", "()Ljava/lang/String;")));
  jstring cls = e->NewStringUTF("io.github.imryuma.newlink.StreamActivity");
  e->CallObjectMethod(intent, e->GetMethodID(ic, "setClassName", "(Ljava/lang/String;Ljava/lang/String;)Landroid/content/Intent;"),
                      pkg, cls);
  // Its own task (with the manifest's taskAffinity): Meta Horizon OS keeps an activity started inside the window's
  // task as part of that 2D panel, and its OpenXR session never becomes visible.
  e->CallObjectMethod(intent, e->GetMethodID(ic, "addFlags", "(I)Landroid/content/Intent;"), jint(0x10000000));  // FLAG_ACTIVITY_NEW_TASK
  // ACTION_MAIN: what Horizon OS expects to switch from a panel to an immersive activity (its VR intent filter).
  jstring main_action = e->NewStringUTF("android.intent.action.MAIN");
  e->CallObjectMethod(intent, e->GetMethodID(ic, "setAction", "(Ljava/lang/String;)Landroid/content/Intent;"), main_action);
  e->DeleteLocalRef(main_action);
  e->CallVoidMethod(act, e->GetMethodID(ac, "startActivity", "(Landroid/content/Intent;)V"), intent);
  if (e->ExceptionCheck()) {
    e->ExceptionDescribe();
    e->ExceptionClear();
    LOGE("window: cannot start the stream activity");
  } else {
    LOGI("window: stream activity started");
  }
  e->DeleteLocalRef(cls);
  e->DeleteLocalRef(pkg);
  e->DeleteLocalRef(intent);
  e->DeleteLocalRef(ac);
  e->DeleteLocalRef(ic);
}

void WindowApp::OnMessage(uint8_t type, const uint8_t* data, size_t size) {
  switch (type) {
    case nlp::kStreamConfig:
      if (size >= offsetof(nlp::StreamConfig, fov)) {
        std::lock_guard<std::mutex> l(cfg_mu_);
        pending_cfg_ = nlp::StreamConfig{};
        std::memcpy(&pending_cfg_, data, std::min(size, sizeof pending_cfg_));
        cfg_pending_ = true;
      }
      break;
    case nlp::kVideo: {
      if (size < sizeof(nlp::VideoHeader) || !video_ready_) break;
      nlp::VideoHeader h;
      std::memcpy(&h, data, sizeof h);
      if (h.eye != 0) break;
      frames_received_++;
      std::lock_guard<std::mutex> l(dec_mu_);
      if (video_ready_ && !decoder_.Submit(h, data + sizeof h, size - sizeof h)) {
        static int64_t asked_ns = 0;   // at most every 200 ms: key frames are the largest (this thread only)
        const int64_t now = NowNs();
        if (now - asked_ns > 200000000) { asked_ns = now; net_.Send(nlp::kKeyFrameRequest, nullptr, 0); }
      }
      break;
    }
    case nlp::kAudio:
      if (size >= sizeof(nlp::AudioHeader)) {
        nlp::AudioHeader h;
        std::memcpy(&h, data, sizeof h);
        size_t frames = (size - sizeof h) / 4;
        if (h.channels == 2 && frames && audio_on_) audio_.Push(reinterpret_cast<const int16_t*>(data + sizeof h), frames);
      }
      break;
    case nlp::kDesktopInfo:
      if (size >= sizeof(nlp::DesktopInfo)) {
        std::lock_guard<std::mutex> l(cfg_mu_);
        std::memcpy(&info_, data, sizeof info_);
      }
      break;
    case nlp::kPing:
      if (size >= sizeof(nlp::Ping)) {
        nlp::Pong p{};
        std::memcpy(&p.pc_time_ns, data, 8);
        net_.Send(nlp::kPong, &p, sizeof p);
      }
      break;
    default: break;
  }
}

void WindowApp::StartDesktop() {
  if (desktop_on_) return;
  desktop_on_ = true;
  was_connected_ = false;
  net_.Start(device_name_, [this](uint8_t t, const uint8_t* d, size_t n) { OnMessage(t, d, n); },
             [this](bool up) { if (!up) video_ready_ = false; });
  LOGI("desktop: waiting for the PC");
}

// close_on_pc false: the PC's streamer stays, for the VR view that takes the desktop over (it waits for it).
void WindowApp::StopDesktop(bool close_on_pc) {
  if (!desktop_on_) return;
  desktop_on_ = false;
  if (close_on_pc && net_.connected()) {
    nlp::DesktopCommand dc{nlp::kDesktopQuit};
    net_.Send(nlp::kDesktopCommand, &dc, sizeof dc);
  }
  mic_.Stop();
  net_.Stop();
  video_ready_ = false;
  {
    std::lock_guard<std::mutex> l(dec_mu_);
    decoder_.Stop();
  }
  if (audio_on_) { audio_.Stop(); audio_on_ = false; }
  for (AImage** im : {&image_, &old_image_})
    if (*im) { AImage_delete(*im); *im = nullptr; }
  for (EGLImageKHR* ei : {&egl_image_, &old_egl_image_})
    if (*ei != EGL_NO_IMAGE_KHR) { eglDestroyImageKHR_(display_, *ei); *ei = EGL_NO_IMAGE_KHR; }
  cfg_ = nlp::StreamConfig{};
  buttons_ = 0;
  LOGI("desktop: closed");
}

void WindowApp::ApplyConfig() {
  nlp::StreamConfig c;
  {
    std::lock_guard<std::mutex> l(cfg_mu_);
    if (!cfg_pending_) return;
    cfg_pending_ = false;
    c = pending_cfg_;
  }
  if (c.mode != nlp::kModeDesktop || !c.width || !c.height || c.width > 8192 || c.height > 8192) {
    LOGI("window: ignored a stream that is not the desktop (mode %u)", c.mode);
    return;
  }
  was_connected_ = true;   // the desktop's streamer is the one connected: its leaving ends the desktop
  video_ready_ = false;
  {
    std::lock_guard<std::mutex> l(dec_mu_);
    decoder_.Stop();
    for (AImage** im : {&image_, &old_image_})
      if (*im) { AImage_delete(*im); *im = nullptr; }
    for (EGLImageKHR* ei : {&egl_image_, &old_egl_image_})
      if (*ei != EGL_NO_IMAGE_KHR) { eglDestroyImageKHR_(display_, *ei); *ei = EGL_NO_IMAGE_KHR; }
    // The PC changed the microphone processing: reopened by UpdateMicrophone.
    if ((c.audio ^ cfg_.audio) & nlp::kMicNoNoiseSuppression) mic_.Stop();
    cfg_ = c;
    video_ready_ = decoder_.Start(c.codec, int(c.width), int(c.height), c.fps);
  }
  if ((c.audio & nlp::kAudioToHeadset) && !audio_on_) audio_on_ = audio_.Start();
  LOGI("desktop: %ux%u, %.0f fps", c.width, c.height, c.fps);
  if (video_ready_) net_.Send(nlp::kKeyFrameRequest, nullptr, 0);
}

void WindowApp::UpdateVideo() {
  if (!video_ready_) return;
  FramePose pose;
  AImage* img = decoder_.AcquireNext(&pose, 0, 0);
  if (!img) return;
  AHardwareBuffer* hb = nullptr;
  if (AImage_getHardwareBuffer(img, &hb) != AMEDIA_OK || !hb) { AImage_delete(img); return; }
  const EGLint attrs[] = {EGL_IMAGE_PRESERVED_KHR, EGL_TRUE, EGL_NONE};
  EGLImageKHR ei = eglCreateImageKHR_(display_, EGL_NO_CONTEXT, EGL_NATIVE_BUFFER_ANDROID,
                                      eglGetNativeClientBufferANDROID_(hb), attrs);
  if (ei == EGL_NO_IMAGE_KHR) { AImage_delete(img); return; }
  if (old_image_) AImage_delete(old_image_);
  if (old_egl_image_ != EGL_NO_IMAGE_KHR) eglDestroyImageKHR_(display_, old_egl_image_);
  old_image_ = image_;
  old_egl_image_ = egl_image_;
  image_ = img;
  egl_image_ = ei;
  glBindTexture(GL_TEXTURE_EXTERNAL_OES, video_tex_);
  glTexParameteri(GL_TEXTURE_EXTERNAL_OES, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
  glTexParameteri(GL_TEXTURE_EXTERNAL_OES, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
  glTexParameteri(GL_TEXTURE_EXTERNAL_OES, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
  glTexParameteri(GL_TEXTURE_EXTERNAL_OES, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
  glEGLImageTargetTexture2DOES_(GL_TEXTURE_EXTERNAL_OES, ei);
  frames_shown_++;
}

// The headset microphone to the PC while its streamer asks for it (kMicToPc) and the window is in front, as the VR
// view does (main.cpp UpdateAudio). Without the permission, asked here once: the VR view asks at its start, which a
// user who only opens the desktop in the window never sees.
void WindowApp::UpdateMicrophone() {
  const bool want = desktop_on_ && net_.connected() && visible_ && (cfg_.audio & nlp::kMicToPc);
  if (!want) {
    if (mic_.running()) { mic_.Stop(); LOGI("microphone stopped"); }
    return;
  }
  if (mic_.lost()) mic_.Stop();   // its device went away: reopened just below
  const int64_t now = NowNs();
  if (mic_.running() || now - mic_tried_ns_ < 1000000000) return;   // a refusal or a failure: again in a second
  mic_tried_ns_ = now;
  if (!HasPermission(env_, app_->activity->clazz, kMicPermission)) {
    if (!mic_permission_asked_) {
      mic_permission_asked_ = true;
      RequestPermissions(env_, app_->activity->clazz, {kMicPermission});
    }
    return;
  }
  StartMicToPc(mic_, net_, &mic_seq_, nullptr, !(cfg_.audio & nlp::kMicNoNoiseSuppression));
}

void WindowApp::SendTelemetry() {
  const int64_t now = NowNs();
  if (now - last_telemetry_ns_ < 1000000000) return;
  const double secs = last_telemetry_ns_ ? double(now - last_telemetry_ns_) / 1e9 : 1.0;
  last_telemetry_ns_ = now;
  DeviceState d = device_.Get();
  nlc::Telemetry t{};
  t.version = 1;
  t.battery_pct = int8_t(d.battery_pct);
  t.charging = int8_t(d.charging);
  t.battery_temp_dc = int16_t(d.battery_temp_dc);
  t.thermal_status = int8_t(d.thermal_status);
  const uint32_t received = frames_received_.exchange(0);
  t.streaming = received > 0 ? 1 : 0;
  t.wifi_mhz = uint32_t(d.wifi_mhz);
  t.wifi_rssi_dbm = d.wifi_rssi_dbm;
  t.wifi_tx_mbps = uint32_t(d.wifi_tx_mbps);
  t.wifi_rx_mbps = uint32_t(d.wifi_rx_mbps);
  t.fps_shown = float(frames_shown_ / secs);
  t.frames_received = received;
  frames_shown_ = 0;
  SharedControl().SendTelemetry(t);
}

void WindowApp::Frame() {
  ApplyConfig();
  Control::Snapshot ctl = SharedControl().Get();
  // The PC answered the desktop request: its streamer connects to the stream, which opens now.
  // Back from the VR view's "Big screen": the desktop again, here (the PC's streamer waits for it).
  if (DesktopBackToWindow().exchange(false)) { SharedControl().Launch(nlc::kDesktop); desktop_asked_ = true; }
  if (desktop_asked_ && ctl.launch_target == nlc::kDesktop && ctl.launch_result >= 0) {
    desktop_asked_ = false;
    if (ctl.launch_result == nlc::kStarted || ctl.launch_result == nlc::kAlreadyRunning) StartDesktop();
  }
  // The PC's streamer went away (desktop closed on the PC, NewLink closed, network lost): back to the home screen.
  if (desktop_on_ && was_connected_ && !net_.connected()) StopDesktop();
  if (!desktop_on_) panel_.HideKeyboard();
  wifi_lock_.Hold(env_, app_->activity->clazz, desktop_on_ && net_.connected());
  UpdateMicrophone();
  SendTelemetry();
  if (surface_ == EGL_NO_SURFACE || !gl_ok_) return;
  EGLint w = 0, h = 0;
  eglQuerySurface(display_, surface_, EGL_WIDTH, &w);
  eglQuerySurface(display_, surface_, EGL_HEIGHT, &h);
  width_ = w;
  height_ = h;
  UpdateVideo();
  const bool showing = desktop_on_ && image_;

  PanelModel m;
  m.ctl = ctl;
  // A desktop started, then left (here or in the VR view): not "opening" any more.
  if (!desktop_asked_ && !desktop_on_ && ctl.launch_target == nlc::kDesktop &&
      (ctl.launch_result == nlc::kStarted || ctl.launch_result == nlc::kAlreadyRunning))
    m.ctl.launch_target = 0;
  m.window = true;
  m.features = features_;
  m.settings = menu_settings_;
  m.usb_sharing = usb_sharing_;
  m.streaming = showing;
  m.desktop = showing;
  {
    std::lock_guard<std::mutex> l(cfg_mu_);
    m.desktop_screen = int(info_.screen);
    m.desktop_screens = int(info_.screen_count);
  }

  // A screen taller than wide (a rotated monitor) gets a portrait window; anything else, a landscape one.
  SetOrientation(showing && cfg_.height > cfg_.width ? 1 : 0);
  float px, py, pw, ph;
  PanelRect(&px, &py, &pw, &ph);
  float pu = -1, pv = -1;
  if (hover_x_ >= 0 && pw > 0 && ph > 0) { pu = (hover_x_ - px) / pw; pv = (hover_y_ - py) / ph; }
  float vu, vv;
  if (showing && InVideo(hover_x_, hover_y_, &vu, &vv)) pu = pv = -1;   // over the PC's screen, not the bar
  PanelAction a = panel_ok_ ? panel_.Update(m, pu, pv, click_) : PanelAction{};
  if (click_ && !panel_.keyboard()) LOGI("window: click at %.2f, %.2f -> action %d", pu, pv, int(a.kind));
  click_ = false;
  FollowUpdate(env_, app_->activity->clazz, ctl, a.kind == PanelAction::kUpdate);
  switch (a.kind) {
    case PanelAction::kChoose: SharedControl().Choose(a.pc); break;
    case PanelAction::kShowList: SharedControl().ShowList(); break;
    case PanelAction::kLinkMode: SharedControl().SetLinkMode(a.value); break;
    case PanelAction::kCallAddress: SharedControl().CallAddress(a.text); break;
    case PanelAction::kUsbSharing: links::UsbSharing(env_, app_->activity->clazz, true); break;
    case PanelAction::kSetting:   // for the VR view, which reads the file when it is shown and may have changed it
      menu_settings_.Load(files_ + "/menu-settings.txt");
      menu_settings_.*a.setting = a.value;
      if (!menu_settings_.Save(files_ + "/menu-settings.txt")) LOGE("window: could not save the menu settings");
      break;
    case PanelAction::kLaunchSteamVr:
      SharedControl().Launch(nlc::kSteamVr);   // an open SteamVR: the PC stops the Library's runtime server
      StartStreamActivity();
      break;
    case PanelAction::kLaunchDesktop: SharedControl().Launch(nlc::kDesktop); desktop_asked_ = true; break;
    case PanelAction::kLaunchLibrary:   // the PC starts its runtime server; the VR activity opens the stream
      SharedControl().Launch(nlc::kLibrary);
      StartStreamActivity();
      break;
    case PanelAction::kSelectScreen:
      if (net_.connected()) {
        nlp::DesktopCommand dc{nlp::kDesktopSelectScreen, uint32_t(a.screen)};
        net_.Send(nlp::kDesktopCommand, &dc, sizeof dc);
      }
      break;
    case PanelAction::kKey: net_.Send(nlp::kKeyPress, &a.key, sizeof a.key); break;
    case PanelAction::kQuitDesktop: StopDesktop(); break;
    case PanelAction::kBigScreen:   // the desktop on the VR view's virtual screen, whose size can change there
      StopDesktop(false);
      SharedControl().Launch(nlc::kDesktop);   // the PC answers "already running"; the VR view takes the stream
      StartStreamActivity();
      break;
    default: break;
  }

  glViewport(0, 0, w, h);
  glDisable(GL_BLEND);
  glClearColor(0, 0, 0, 0);   // see-through around the panel's rounded card and the PC's screen
  glClear(GL_COLOR_BUFFER_BIT);
  if (showing) {
    const float bar = BarHeight();
    const float aw = float(w), ah = float(h) - bar;
    const float s = std::min(aw / float(cfg_.width), ah / float(cfg_.height));
    const int vw = int(float(cfg_.width) * s), vh = int(float(cfg_.height) * s);
    glViewport((w - vw) / 2, int(bar + (ah - float(vh)) / 2), vw, vh);   // GL's y goes up: above the bar
    glUseProgram(video_program_);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_EXTERNAL_OES, video_tex_);
    glUniform1i(glGetUniformLocation(video_program_, "tex"), 0);
    glUniform3f(glGetUniformLocation(video_program_, "corner"), float(vw), float(vh), float(w) * 0.015f);
    glBindVertexArray(vao_);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    glViewport(0, 0, w, h);
  }
  if (panel_ok_) {
    glViewport(int(px), int(float(h) - py - ph), int(pw), int(ph));   // GL's y goes up
    panel_.Draw(showing);
  }
  eglSwapBuffers(display_, surface_);
  if (!first_frame_logged_) { first_frame_logged_ = true; LOGI("window: +%d ms: first frame %dx%d", Ms(), w, h); }
}

void WindowApp::SetOrientation(int orientation) {
  if (orientation == orientation_) return;
  orientation_ = orientation;
  JNIEnv* e = env_;
  jobject act = app_->activity->clazz;
  jclass ac = e->GetObjectClass(act);
  const int t0 = Ms();
  e->CallVoidMethod(act, e->GetMethodID(ac, "setRequestedOrientation", "(I)V"), jint(orientation));
  if (e->ExceptionCheck()) { e->ExceptionClear(); LOGE("window: cannot change orientation"); }
  else LOGI("window: %s (%d ms)", orientation == 1 ? "portrait" : "landscape", Ms() - t0);
  e->DeleteLocalRef(ac);
}

void WindowApp::Run() {
  started_ns_ = NowNs();
  if (VrHome()) {   // no window: straight to the VR view, which has the whole home
    app_->activity->vm->AttachCurrentThread(&env_, nullptr);
    StartStreamActivity();
    ANativeActivity_finish(app_->activity);
    while (!app_->destroyRequested) {
      int events;
      android_poll_source* source;
      if (ALooper_pollOnce(200, nullptr, &events, reinterpret_cast<void**>(&source)) >= 0 && source)
        source->process(app_, source);
    }
    app_->activity->vm->DetachCurrentThread();
    return;
  }
  // NativeActivity makes its window RGB_565 (opaque): with alpha, the corners around the panel's card are see-through.
  ANativeActivity_setWindowFormat(app_->activity, WINDOW_FORMAT_RGBA_8888);
  app_->userData = this;
  app_->onAppCmd = OnCmd;
  app_->onInputEvent = OnInput;
  app_->activity->vm->AttachCurrentThread(&env_, nullptr);
  files_ = app_->activity->internalDataPath ? app_->activity->internalDataPath : ".";
  char model[PROP_VALUE_MAX] = "";
  __system_property_get("ro.product.model", model);
  // Tests: `setprop debug.newlink.model "Quest 3"` reports another model, to try the driver's headset switch.
  char test_model[PROP_VALUE_MAX] = "";
  if (__system_property_get("debug.newlink.model", test_model) > 0) std::strcpy(model, test_model);
  device_name_ = model[0] ? model : "PICO";
  links::Init(app_->activity->vm, app_->activity->clazz);
  usb_sharing_ = links::UsbSharing(env_, app_->activity->clazz, false);
  StartSharedControl(files_, device_name_);
  nlc::Capabilities caps;
  if (!LoadCapabilities(files_, &caps)) BasicCapabilities(&caps);
  SharedControl().SetCapabilities(caps);
  features_ = caps.features;
  menu_settings_.Load(files_ + "/menu-settings.txt");
  device_.Start(app_->activity->vm, app_->activity->clazz);
  if (!InitEgl()) LOGE("window: EGL unavailable");
  LOGI("window: ready, %s", device_name_.c_str());
  while (!app_->destroyRequested) {
    int events;
    android_poll_source* source;
    // Drawn about 60 times a second while shown (eglSwapBuffers waits for the display); otherwise only the events.
    // At most a few sources per frame: while the system pointer is over the window its hover events never stop
    // coming, and draining them all first kept the window from ever drawing until the pointer left.
    const int timeout = surface_ != EGL_NO_SURFACE ? 0 : 200;
    for (int n = 0; n < 8 && ALooper_pollOnce(n == 0 ? timeout : 0, nullptr, &events,
                                              reinterpret_cast<void**>(&source)) >= 0; n++) {
      if (source) source->process(app_, source);
      if (app_->destroyRequested) break;
    }
    if (app_->destroyRequested) break;
    Frame();
  }
  StopDesktop();
  device_.Stop();
  if (panel_ok_) panel_.Shutdown();
  DestroySurface();
  if (context_ != EGL_NO_CONTEXT) eglDestroyContext(display_, context_);
  if (display_ != EGL_NO_DISPLAY) eglTerminate(display_);
  wifi_lock_.Release(env_);
  app_->activity->vm->DetachCurrentThread();
}

}  // namespace

void RunWindowApp(android_app* app) {
  WindowApp w(app);
  w.Run();
}
