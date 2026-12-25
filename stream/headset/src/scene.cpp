#include "scene.h"

#include <EGL/egl.h>
#include <android/log.h>

#include <algorithm>

#include <cmath>
#include <cstdint>
#include <cstring>
#include <ctime>
#include <string>

#define LOGE(...) __android_log_print(ANDROID_LOG_ERROR, "NewLink", __VA_ARGS__)

namespace {

const char* kFullVs = R"(#version 300 es
out vec2 ndc;
void main() {
  vec2 p = vec2(float((gl_VertexID << 1) & 2), float(gl_VertexID & 2));
  ndc = p * 2.0 - 1.0;
  gl_Position = vec4(ndc, 0.0, 1.0);
})";
// Linear colours: the swapchain is sRGB. The PC app's Dark theme as a place: a near-black night, dim ribbons of
// blue, violet and teal above the horizon, a dark floor at y = 0 (stage space) with a grid every 0.8 m in the accent,
// fading with distance, and a faint pool of light under the user.
// The sky goes first into a small picture (DrawSky) that the room reads: computed for every pixel of both eyes, its
// ribbons took two thirds of the room's GPU time.
const char* kSkyFs = R"(#version 300 es
precision highp float;
uniform float time;   // seconds, wrapped
in vec2 ndc;          // azimuth / pi, height of the direction
out vec4 color;
const vec3 kBg1 = vec3(0.0006, 0.0006, 0.0015), kBg2 = vec3(0.0021, 0.0018, 0.0103);   // #020205, #07061a
const vec3 kRib1 = vec3(0.012, 0.023, 0.238), kRib2 = vec3(0.044, 0.014, 0.188), kRib3 = vec3(0.003, 0.069, 0.076);
const float kStep = 6.2831853 / 120.0;   // time wraps every 120 s
float band(float x, float centre, float width) { float k = (x - centre) / width; return exp(-k * k); }
void main() {
  float h = ndc.y, az = ndc.x * 3.14159265;   // whole multiples of az only: no seam behind the user
  // The ribbons drift and breathe slowly; every speed is a whole multiple of kStep, so the wrap of time is unseen.
  float t1 = kStep * time, t2 = 2.0 * t1, t3 = 3.0 * t1;
  vec3 c = mix(kBg2, kBg1, smoothstep(-0.05, 0.7, h));
  c += mix(kRib1, kRib2, 0.5 + 0.5 * sin(az + 0.8 + t2)) * band(h, 0.20 + 0.07 * sin(2.0 * az + 0.6 - t3), 0.08) * (0.09 + 0.02 * sin(t2));
  c += mix(kRib2, kRib3, 0.5 + 0.5 * sin(2.0 * az + 1.0 - t3)) * band(h, 0.42 + 0.06 * sin(3.0 * az + 2.1 + t2), 0.06) * (0.06 + 0.015 * sin(t3 + 2.0));
  c += kRib3 * band(h, 0.62 + 0.05 * sin(az - 1.3 + t3), 0.05) * (0.035 + 0.01 * sin(t1 + 4.0));
  color = vec4(c + kRib1 * exp(-abs(h) * 14.0) * 0.05, 1.0);   // a glow along the horizon
})";
const char* kRoomFs = R"(#version 300 es
precision highp float;
uniform vec4 tans;   // tangents: left, right, down, up
uniform vec4 q;      // eye orientation
uniform vec3 eye;
uniform highp sampler2D sky;
in vec2 ndc;
out vec4 color;
const vec3 kBg1 = vec3(0.0006, 0.0006, 0.0015), kRib1 = vec3(0.012, 0.023, 0.238);
const vec3 kAccent = vec3(0.162, 0.246, 1.0), kAccent2 = vec3(0.337, 0.198, 0.871);     // #7088ff, #9d7bf0
vec3 rot(vec4 q, vec3 v) { vec3 t = 2.0 * cross(q.xyz, v); return v + q.w * t + cross(q.xyz, t); }
void main() {
  vec2 s = ndc * 0.5 + 0.5;
  vec3 d = normalize(rot(q, vec3(mix(tans.x, tans.y, s.x), mix(tans.z, tans.w, s.y), -1.0)));
  vec3 c = texture(sky, vec2(atan(d.x, -d.z) * 0.15915494, d.y * 0.5) + 0.5).rgb;
  if (d.y < -0.002 && eye.y > 0.0) {
    float t = -eye.y / d.y;
    vec2 p = eye.xz + t * d.xz;
    vec2 g = p / 0.8;
    vec2 w = max(fwidth(g), vec2(1e-4));
    vec2 a = abs(fract(g - 0.5) - 0.5) / w;
    float line = 1.0 - min(min(a.x, a.y), 1.0);
    float fade = exp(-t * 0.12);
    vec2 u = p - eye.xz;
    vec3 floor_c = mix(kBg1 * 0.6, c, 0.35) + kRib1 * exp(-dot(u, u) * 0.12) * 0.025;
    c = floor_c + mix(kAccent2, kAccent, fade) * 0.12 * line * fade;
  }
  color = vec4(c, 1.0);
})";
const char* kVeilFs = R"(#version 300 es
precision mediump float;
uniform float alpha;
in vec2 ndc;
out vec4 color;
void main() { color = vec4(0.0, 0.0, 0.0, alpha); })";
// How much of a virtual point (base space) shows in front of the real room: 0 where something real is in front of it.
// Put before the fragment shaders below, with OCCLUDE defined, when there is a depth picture of the room.
const char* kEnvGlsl = R"(
uniform highp sampler2DArray env;
uniform highp vec4 env_q;     // the depth view's inverse orientation
uniform highp vec3 env_p;
uniform highp vec4 env_t;     // its tangents: left, right, down, up
uniform highp vec2 env_z;     // 1 / metres = x - depth * y
uniform highp float env_eye;
highp vec3 EnvRot(highp vec4 q, highp vec3 v) { highp vec3 t = 2.0 * cross(q.xyz, v); return v + q.w * t + cross(q.xyz, t); }
highp float Hidden(highp vec2 uv, highp float z) {
  highp float d = texture(env, vec3(uv, env_eye)).r;
  if (d <= 0.0) return 0.0;   // nothing measured there
  highp float real = 1.0 / max(env_z.x - d * env_z.y, 0.05);
  // From 2 to 6 cm in front: the real controller, in the same place as its model, does not hide it. Only what is within
  // reach hides: a wall nearer than the panel must not make it, and this switch, impossible to find.
  return smoothstep(0.02, 0.06, z - real) * (1.0 - smoothstep(1.3, 1.6, real));
}
highp float Visible(highp vec3 at) {
  highp vec3 d = EnvRot(env_q, at - env_p);
  if (d.z > -0.05) return 1.0;
  highp vec2 uv = (d.xy / -d.z - env_t.xz) / (env_t.yw - env_t.xz);
  if (min(uv.x, uv.y) < 0.0 || max(uv.x, uv.y) > 1.0) return 1.0;
  highp vec2 px = 0.75 / vec2(textureSize(env, 0).xy);   // the depth picture is coarse: four points around soften it
  return 1.0 - 0.2 * (Hidden(uv, -d.z) + Hidden(uv + px, -d.z) + Hidden(uv - px, -d.z) +
                      Hidden(uv + vec2(px.x, -px.y), -d.z) + Hidden(uv + vec2(-px.x, px.y), -d.z));
}
)";
const char* kMaskFs = R"(#version 300 es
precision highp float;
uniform vec4 quad_q;
uniform vec3 quad_p;
uniform vec2 quad_half;   // half its size, metres
in vec2 ndc;
out vec4 color;
void main() { color = vec4(Visible(quad_p + EnvRot(quad_q, vec3(ndc * quad_half, 0.0)))); })";
const char* kRayVs = R"(#version 300 es
uniform vec4 pts[4];
out float k;
#ifdef OCCLUDE
uniform vec3 ends[2];
out highp vec3 at;
#endif
void main() {
  k = gl_VertexID < 2 ? 0.0 : 1.0;
#ifdef OCCLUDE
  at = gl_VertexID < 2 ? ends[0] : ends[1];
#endif
  gl_Position = pts[gl_VertexID];
})";
const char* kRayFs = R"(#version 300 es
precision mediump float;
in float k;
#ifdef OCCLUDE
in highp vec3 at;
#endif
out vec4 color;
void main() {   // the accent gradient, #7088ff to #9d7bf0, fading along the ray
  float a = mix(0.85, 0.25, k);
#ifdef OCCLUDE
  a *= Visible(at);
#endif
  color = vec4(mix(vec3(0.162, 0.246, 1.0), vec3(0.337, 0.198, 0.871), k) * a, a);
})";
// Controller models: grip space -> stage (mq, mp) -> eye (eq: the eye's inverse orientation, ep) -> clip, from the
// view's tangents, near 2 cm, far 20 m. Lit in eye space.
const char* kModelVs = R"(#version 300 es
layout(location = 0) in vec3 pos;    // 0.1 mm steps
layout(location = 1) in vec3 nrm;
layout(location = 2) in vec2 tc;
layout(location = 3) in vec4 tint;   // sRGB, a: 1 textured, 0 the tint alone
uniform vec4 mq, eq;
uniform vec3 mp, ep;
uniform vec4 proj;   // 2 / (right - left), 2 / (up - down), their centres
out vec3 v;          // eye-space position
out vec3 n;
out vec3 up;         // the world's up, in eye space
out vec2 uv;
out vec4 c;
#ifdef OCCLUDE
out highp vec3 at;
#endif
vec3 rot(vec4 q, vec3 v) { vec3 t = 2.0 * cross(q.xyz, v); return v + q.w * t + cross(q.xyz, t); }
void main() {
#ifdef OCCLUDE
  at = mp + rot(mq, pos * 1e-4);
#endif
  v = rot(eq, mp + rot(mq, pos * 1e-4) - ep);
  n = rot(eq, rot(mq, nrm));
  up = rot(eq, vec3(0.0, 1.0, 0.0));
  uv = tc;
  c = vec4(pow(tint.rgb, vec3(2.2)), tint.a);
  const float zn = 0.02, zf = 20.0;
  gl_Position = vec4(proj.x * (v.x + proj.z * v.z), proj.y * (v.y + proj.w * v.z),
                     -(zf + zn) / (zf - zn) * v.z - 2.0 * zf * zn / (zf - zn), -v.z);
})";
// A key light above the viewer's head, a sky/floor hemisphere ambient, a soft Blinn-Phong highlight and a cool
// fresnel rim, so that dark plastic still shows its shape. Linear out: the swapchain is sRGB.
const char* kModelFs = R"(#version 300 es
precision mediump float;
uniform sampler2D tex;   // sRGB: sampled linear
in vec3 v;
in vec3 n;
in vec3 up;
in vec2 uv;
in vec4 c;
#ifdef OCCLUDE
in highp vec3 at;
#endif
out vec4 color;
void main() {
  vec3 N = normalize(n), V = normalize(-v), U = normalize(up);
  vec3 L = normalize(V + 1.3 * U + 0.4 * cross(U, V));   // from above, a little to the side
  vec3 base = mix(c.rgb, texture(tex, uv).rgb, c.a);
  float nv = max(dot(N, V), 0.0);
  vec3 ambient = mix(vec3(0.05, 0.05, 0.06), vec3(0.22, 0.24, 0.30), 0.5 + 0.5 * dot(N, U));
  float spec = pow(max(dot(N, normalize(L + V)), 0.0), 40.0) * 0.22;
  float rim = pow(1.0 - nv, 4.0) * 0.12;
  color = vec4(base * (ambient + 0.9 * max(dot(N, L), 0.0)) + spec + rim * vec3(0.55, 0.62, 0.85), 1.0);
#ifdef OCCLUDE
  color *= Visible(at);   // premultiplied, as its layer
#endif
})";

// occlude: with the room's depth (kEnvGlsl).
GLuint Program(const char* vs, const char* fs, bool occlude = false) {
  auto compile = [&](GLenum type, const char* src) {
    GLuint s = glCreateShader(type);
    std::string with;
    if (occlude) {   // after the version, which must stay first
      with = src;
      with.insert(with.find('\n') + 1, std::string("#define OCCLUDE 1\n") + (type == GL_FRAGMENT_SHADER ? kEnvGlsl : ""));
      src = with.c_str();
    }
    glShaderSource(s, 1, &src, nullptr);
    glCompileShader(s);
    GLint ok = 0;
    glGetShaderiv(s, GL_COMPILE_STATUS, &ok);
    if (!ok) {
      char log[1024];
      glGetShaderInfoLog(s, sizeof log, nullptr, log);
      LOGE("scene shader: %s", log);
    }
    return s;
  };
  GLuint p = glCreateProgram();
  glAttachShader(p, compile(GL_VERTEX_SHADER, vs));
  glAttachShader(p, compile(GL_FRAGMENT_SHADER, fs));
  glLinkProgram(p);
  GLint ok = 0;
  glGetProgramiv(p, GL_LINK_STATUS, &ok);
  return ok ? p : 0;
}

XrVector3f Rot(const XrQuaternionf& q, const XrVector3f& v) {
  XrVector3f u{q.x, q.y, q.z};
  auto cross = [](const XrVector3f& a, const XrVector3f& b) {
    return XrVector3f{a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x};
  };
  XrVector3f t = cross(u, v);
  t = {2 * t.x, 2 * t.y, 2 * t.z};
  XrVector3f c = cross(u, t);
  return {v.x + q.w * t.x + c.x, v.y + q.w * t.y + c.y, v.z + q.w * t.z + c.z};
}

}  // namespace

bool Scene::Init() {
  room_ = Program(kFullVs, kRoomFs);
  sky_ = Program(kFullVs, kSkyFs);
  glGenTextures(1, &sky_tex_);
  glBindTexture(GL_TEXTURE_2D, sky_tex_);
  glTexStorage2D(GL_TEXTURE_2D, 1, GL_RGBA16F, kSkyWidth, kSkyHeight);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_REPEAT);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
  glGenFramebuffers(1, &sky_fbo_);
  glBindFramebuffer(GL_FRAMEBUFFER, sky_fbo_);
  glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, sky_tex_, 0);
  if (glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) LOGE("scene: no picture for the sky, drawn black");
  glBindFramebuffer(GL_FRAMEBUFFER, 0);
  veil_ = Program(kFullVs, kVeilFs);
  ray_ = Program(kRayVs, kRayFs);
  model_ = Program(kModelVs, kModelFs);
  glGenVertexArrays(1, &vao_);
  GLint n = 0;
  glGetIntegerv(GL_NUM_EXTENSIONS, &n);
  for (GLint i = 0; i < n; i++) {
    const char* e = reinterpret_cast<const char*>(glGetStringi(GL_EXTENSIONS, GLuint(i)));
    if (!std::strcmp(e, "GL_EXT_texture_filter_anisotropic")) glGetFloatv(0x84FF, &aniso_);   // MAX_TEXTURE_MAX_ANISOTROPY
    if (!std::strcmp(e, "GL_EXT_multisampled_render_to_texture")) {
      rbo_ms_ = reinterpret_cast<decltype(rbo_ms_)>(eglGetProcAddress("glRenderbufferStorageMultisampleEXT"));
      tex_ms_ = reinterpret_cast<decltype(tex_ms_)>(eglGetProcAddress("glFramebufferTexture2DMultisampleEXT"));
    }
  }
  return room_ && veil_ && ray_;   // without model_, no controller is drawn
}

namespace {

// assets/<name> as one buffer; nullptr when missing.
AAsset* OpenAsset(AAssetManager* assets, const std::string& name, const uint8_t** data, size_t* size) {
  AAsset* a = AAssetManager_open(assets, name.c_str(), AASSET_MODE_BUFFER);
  if (!a) return nullptr;
  *data = static_cast<const uint8_t*>(AAsset_getBuffer(a));
  *size = size_t(AAsset_getLength(a));
  if (!*data) {
    AAsset_close(a);
    return nullptr;
  }
  return a;
}

// uint32 width, height, level count, then each level's ETC1 blocks (sRGB), down to 4 texels: 0 when unreadable.
GLuint LoadTexture(AAssetManager* assets, const std::string& name, float aniso) {
  const uint8_t* d = nullptr;
  size_t size = 0;
  AAsset* a = OpenAsset(assets, name, &d, &size);
  if (!a) return 0;
  uint32_t h3[3] = {};
  if (size >= 12) std::memcpy(h3, d, 12);
  const uint32_t w = h3[0], h = h3[1], levels = h3[2];
  size_t need = 12;
  for (uint32_t l = 0; l < levels && l < 16; l++) need += size_t(std::max(1u, (w >> l) / 4)) * std::max(1u, (h >> l) / 4) * 8;
  if (size < 12 || !w || !h || w > 4096 || h > 4096 || !levels || levels > 16 || size != need) {
    LOGE("controller texture %s unreadable", name.c_str());
    AAsset_close(a);
    return 0;
  }
  GLuint t = 0;
  glGenTextures(1, &t);
  glBindTexture(GL_TEXTURE_2D, t);
  // ETC1 blocks are valid ETC2 ones (core in GLES 3), here decoded as sRGB.
  glTexStorage2D(GL_TEXTURE_2D, GLsizei(levels), GL_COMPRESSED_SRGB8_ETC2, GLsizei(w), GLsizei(h));
  size_t at = 12;
  for (uint32_t l = 0; l < levels; l++) {
    const GLsizei lw = GLsizei(std::max(1u, w >> l)), lh = GLsizei(std::max(1u, h >> l));
    const size_t bytes = size_t(std::max(1u, (w >> l) / 4)) * std::max(1u, (h >> l) / 4) * 8;
    glCompressedTexSubImage2D(GL_TEXTURE_2D, GLint(l), 0, 0, lw, lh, GL_COMPRESSED_SRGB8_ETC2, GLsizei(bytes), d + at);
    at += bytes;
  }
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
  if (aniso > 0) glTexParameterf(GL_TEXTURE_2D, 0x84FE, std::min(aniso, 4.0f));   // TEXTURE_MAX_ANISOTROPY
  glBindTexture(GL_TEXTURE_2D, 0);
  AAsset_close(a);
  return t;
}

}  // namespace

bool Scene::LoadControllers(AAssetManager* assets, const char* profile) {
  for (int side = 0; side < 2; side++) {
    const std::string base = std::string("controllers/") + profile + (side ? "_right" : "_left");
    const uint8_t* d = nullptr;
    size_t size = 0;
    AAsset* a = OpenAsset(assets, base + ".bin", &d, &size);
    if (!a) {
      LOGE("controller model %s.bin missing", base.c_str());
      return false;
    }
    uint32_t nv = 0, ni = 0;
    if (size >= 8) {
      std::memcpy(&nv, d, 4);
      std::memcpy(&ni, d + 4, 4);
    }
    const size_t vbytes = size_t(nv) * 20;
    if (size < 8 || nv > 65535 || size != 8 + vbytes + size_t(ni) * 2) {
      LOGE("controller model %s.bin unreadable", base.c_str());
      AAsset_close(a);
      return false;
    }
    Mesh& m = mesh_[side];
    glGenVertexArrays(1, &m.vao);
    glGenBuffers(1, &m.vbo);
    glGenBuffers(1, &m.ibo);
    glBindVertexArray(m.vao);
    glBindBuffer(GL_ARRAY_BUFFER, m.vbo);
    glBufferData(GL_ARRAY_BUFFER, GLsizeiptr(vbytes), d + 8, GL_STATIC_DRAW);
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, m.ibo);
    glBufferData(GL_ELEMENT_ARRAY_BUFFER, GLsizeiptr(ni) * 2, d + 8 + vbytes, GL_STATIC_DRAW);
    // Vertex (20 bytes): int16 x y z, snorm16 normal, unorm16 u v, uint8 sRGB tint + textured flag.
    glEnableVertexAttribArray(0);
    glVertexAttribPointer(0, 3, GL_SHORT, GL_FALSE, 20, reinterpret_cast<void*>(0));
    glEnableVertexAttribArray(1);
    glVertexAttribPointer(1, 3, GL_SHORT, GL_TRUE, 20, reinterpret_cast<void*>(6));
    glEnableVertexAttribArray(2);
    glVertexAttribPointer(2, 2, GL_UNSIGNED_SHORT, GL_TRUE, 20, reinterpret_cast<void*>(12));
    glEnableVertexAttribArray(3);
    glVertexAttribPointer(3, 4, GL_UNSIGNED_BYTE, GL_TRUE, 20, reinterpret_cast<void*>(16));
    glBindVertexArray(0);
    m.count = GLsizei(ni);
    AAsset_close(a);
    // Shared by both sides when the same: loaded once.
    m.tex = LoadTexture(assets, base + ".tex", aniso_);
    if (!m.tex)
      m.tex = side && mesh_[0].tex ? mesh_[0].tex
                                   : LoadTexture(assets, std::string("controllers/") + profile + ".tex", aniso_);
    if (!m.tex) LOGE("controller texture for %s missing: drawn black", base.c_str());
  }
  return model_ != 0;
}

bool Scene::AttachMultisampled(GLuint texture, GLuint depth, int w, int h) {
  if (!rbo_ms_ || !tex_ms_) return false;
  GLint max = 0;
  glGetIntegerv(0x8D57, &max);   // MAX_SAMPLES_EXT
  const GLsizei samples = std::min(4, int(max));
  if (samples < 2) return false;
  tex_ms_(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, texture, 0, samples);
  glBindRenderbuffer(GL_RENDERBUFFER, depth);
  rbo_ms_(GL_RENDERBUFFER, samples, GL_DEPTH_COMPONENT24, w, h);
  glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_RENDERBUFFER, depth);
  return glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE;
}

void Scene::DrawController(const XrPosef& eye, const XrFovf& fov, int side, const XrPosef& grip) {
  const Mesh& m = mesh_[side];
  if (!m.count || !model_) return;
  const GLuint prog = depth_ && depth_model_ ? depth_model_ : model_;
  const float tl = std::tan(fov.angleLeft), tr = std::tan(fov.angleRight), td = std::tan(fov.angleDown),
              tu = std::tan(fov.angleUp);
  glDisable(GL_BLEND);
  glEnable(GL_DEPTH_TEST);
  glUseProgram(prog);
  if (prog == depth_model_) SetDepthUniforms(prog);
  const auto& q = grip.orientation;
  const auto& e = eye.orientation;
  glUniform4f(glGetUniformLocation(prog, "mq"), q.x, q.y, q.z, q.w);
  glUniform3f(glGetUniformLocation(prog, "mp"), grip.position.x, grip.position.y, grip.position.z);
  glUniform4f(glGetUniformLocation(prog, "eq"), -e.x, -e.y, -e.z, e.w);
  glUniform3f(glGetUniformLocation(prog, "ep"), eye.position.x, eye.position.y, eye.position.z);
  glUniform4f(glGetUniformLocation(prog, "proj"), 2 / (tr - tl), 2 / (tu - td), (tr + tl) / 2, (tu + td) / 2);
  glActiveTexture(GL_TEXTURE0);
  glBindTexture(GL_TEXTURE_2D, m.tex);   // the sampler is unit 0 by default
  glBindVertexArray(m.vao);
  glDrawElements(GL_TRIANGLES, m.count, GL_UNSIGNED_SHORT, nullptr);
  glBindVertexArray(0);
  glBindTexture(GL_TEXTURE_2D, 0);
  glDisable(GL_DEPTH_TEST);
}

void Scene::SetRoomDepth(const EnvironmentDepth::Frame* depth, int eye) {
  depth_ = depth;
  depth_eye_ = eye;
  if (!depth || depth_built_) return;
  depth_built_ = true;
  depth_ray_ = Program(kRayVs, kRayFs, true);
  depth_model_ = Program(kModelVs, kModelFs, true);
  depth_mask_ = Program(kFullVs, kMaskFs, true);
}

// The depth picture goes to unit 1: unit 0 is the drawing's own.
void Scene::SetDepthUniforms(GLuint program) {
  const XrQuaternionf& q = depth_->pose[depth_eye_].orientation;
  const XrVector3f& p = depth_->pose[depth_eye_].position;
  const XrFovf& f = depth_->fov[depth_eye_];
  glActiveTexture(GL_TEXTURE1);
  glBindTexture(GL_TEXTURE_2D_ARRAY, depth_->texture);
  glActiveTexture(GL_TEXTURE0);
  glUniform1i(glGetUniformLocation(program, "env"), 1);
  glUniform4f(glGetUniformLocation(program, "env_q"), -q.x, -q.y, -q.z, q.w);
  glUniform3f(glGetUniformLocation(program, "env_p"), p.x, p.y, p.z);
  glUniform4f(glGetUniformLocation(program, "env_t"), std::tan(f.angleLeft), std::tan(f.angleRight),
              std::tan(f.angleDown), std::tan(f.angleUp));
  glUniform2f(glGetUniformLocation(program, "env_z"), depth_->z0, depth_->z1);
  glUniform1f(glGetUniformLocation(program, "env_eye"), float(depth_eye_));
}

void Scene::HideBehindRoom(const XrPosef& pose, float w, float h) {
  if (!depth_ || !depth_mask_) return;
  glEnable(GL_BLEND);
  glBlendFunc(GL_ZERO, GL_SRC_ALPHA);   // what is there, times how much of it shows
  glUseProgram(depth_mask_);
  SetDepthUniforms(depth_mask_);
  glUniform4f(glGetUniformLocation(depth_mask_, "quad_q"), pose.orientation.x, pose.orientation.y, pose.orientation.z,
              pose.orientation.w);
  glUniform3f(glGetUniformLocation(depth_mask_, "quad_p"), pose.position.x, pose.position.y, pose.position.z);
  glUniform2f(glGetUniformLocation(depth_mask_, "quad_half"), w / 2, h / 2);
  glBindVertexArray(vao_);
  glDrawArrays(GL_TRIANGLES, 0, 3);
  glDisable(GL_BLEND);
}

void Scene::DrawSky() {
  glBindFramebuffer(GL_FRAMEBUFFER, sky_fbo_);
  glViewport(0, 0, kSkyWidth, kSkyHeight);
  glDisable(GL_BLEND);
  glUseProgram(sky_);
  timespec ts;
  clock_gettime(CLOCK_MONOTONIC, &ts);
  glUniform1f(glGetUniformLocation(sky_, "time"), float(ts.tv_sec % 120) + float(ts.tv_nsec) * 1e-9f);
  glBindVertexArray(vao_);
  glDrawArrays(GL_TRIANGLES, 0, 3);
  glBindFramebuffer(GL_FRAMEBUFFER, 0);
}

void Scene::DrawRoom(const XrPosef& eye, const XrFovf& fov) {
  glDisable(GL_BLEND);
  glUseProgram(room_);
  glUniform4f(glGetUniformLocation(room_, "tans"), std::tan(fov.angleLeft), std::tan(fov.angleRight),
              std::tan(fov.angleDown), std::tan(fov.angleUp));
  const auto& q = eye.orientation;
  glUniform4f(glGetUniformLocation(room_, "q"), q.x, q.y, q.z, q.w);
  glUniform3f(glGetUniformLocation(room_, "eye"), eye.position.x, eye.position.y, eye.position.z);
  glActiveTexture(GL_TEXTURE0);
  glBindTexture(GL_TEXTURE_2D, sky_tex_);   // the sampler is unit 0 by default
  glBindVertexArray(vao_);
  glDrawArrays(GL_TRIANGLES, 0, 3);
}

void Scene::DrawVeil(float alpha) {
  glEnable(GL_BLEND);
  glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA);   // black: already premultiplied, as over a keyed picture
  glUseProgram(veil_);
  glUniform1f(glGetUniformLocation(veil_, "alpha"), alpha);
  glBindVertexArray(vao_);
  glDrawArrays(GL_TRIANGLES, 0, 3);
  glDisable(GL_BLEND);
}

void Scene::DrawRay(const XrPosef& eye, const XrFovf& fov, const XrVector3f& from, const XrVector3f& to) {
  XrQuaternionf inv{-eye.orientation.x, -eye.orientation.y, -eye.orientation.z, eye.orientation.w};
  auto view = [&](const XrVector3f& p) {
    return Rot(inv, {p.x - eye.position.x, p.y - eye.position.y, p.z - eye.position.z});
  };
  XrVector3f a = view(from), b = view(to);
  if (a.z > -0.02f || b.z > -0.02f) return;   // behind or too close to the eye: not worth clipping
  XrVector3f d{b.x - a.x, b.y - a.y, b.z - a.z}, m{a.x + b.x, a.y + b.y, a.z + b.z};
  XrVector3f s{d.y * m.z - d.z * m.y, d.z * m.x - d.x * m.z, d.x * m.y - d.y * m.x};   // across the ray, facing the eye
  float n = std::sqrt(s.x * s.x + s.y * s.y + s.z * s.z);
  if (n < 1e-6f) return;
  const float half = 0.0025f;
  s = {s.x / n * half, s.y / n * half, s.z / n * half};
  float tl = std::tan(fov.angleLeft), tr = std::tan(fov.angleRight), td = std::tan(fov.angleDown),
        tu = std::tan(fov.angleUp);
  float pts[16];
  const XrVector3f v[4] = {{a.x + s.x, a.y + s.y, a.z + s.z}, {a.x - s.x, a.y - s.y, a.z - s.z},
                           {b.x + s.x, b.y + s.y, b.z + s.z}, {b.x - s.x, b.y - s.y, b.z - s.z}};
  for (int i = 0; i < 4; i++) {
    float w = -v[i].z;
    float x = (v[i].x / w - (tr + tl) / 2) * 2 / (tr - tl);
    float y = (v[i].y / w - (tu + td) / 2) * 2 / (tu - td);
    pts[4 * i] = x * w;
    pts[4 * i + 1] = y * w;
    pts[4 * i + 2] = 0;
    pts[4 * i + 3] = w;
  }
  glEnable(GL_BLEND);
  glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
  const GLuint prog = depth_ && depth_ray_ ? depth_ray_ : ray_;
  glUseProgram(prog);
  if (prog == depth_ray_) {
    SetDepthUniforms(prog);
    const float ends[6] = {from.x, from.y, from.z, to.x, to.y, to.z};
    glUniform3fv(glGetUniformLocation(prog, "ends"), 2, ends);
  }
  glUniform4fv(glGetUniformLocation(prog, "pts"), 4, pts);
  glBindVertexArray(vao_);
  glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
  glDisable(GL_BLEND);
}
