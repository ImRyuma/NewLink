// What the headset draws around the panel: a dark room with a floor grid when no picture comes from the PC, a dim
// veil over the game while the menu is open, the controller ray and the controllers' 3D models.
#pragma once
#include <GLES3/gl3.h>
#include <android/asset_manager.h>

#define XR_USE_GRAPHICS_API_OPENGL_ES
#include <openxr/openxr.h>

class Scene {
 public:
  bool Init();
  // The room's sky, once per frame before DrawRoom. Leaves no framebuffer bound.
  void DrawSky();
  // eye: the eye's pose in the base (stage) space, fov its field of view. Draws into the bound framebuffer.
  void DrawRoom(const XrPosef& eye, const XrFovf& fov);
  void DrawVeil(float alpha);
  void DrawRay(const XrPosef& eye, const XrFovf& fov, const XrVector3f& from, const XrVector3f& to);
  // The controllers' meshes and textures, assets/controllers/<profile>_left|right.bin and .tex (or <profile>.tex for
  // both sides), from convert_webxr_controllers.py --headset.
  bool LoadControllers(AAssetManager* assets, const char* profile);
  bool HasControllers() const { return mesh_[0].count && mesh_[1].count; }
  // Controller `side` (0 left) at its OpenXR grip pose, depth-tested: the bound framebuffer needs a depth buffer.
  void DrawController(const XrPosef& eye, const XrFovf& fov, int side, const XrPosef& grip);
  // Its battery on the handle, once it is drawn: four lights, lit from 30, 60 and 90 % as in SteamVR. Nothing for an unknown level (-1).
  void DrawBattery(const XrPosef& eye, const XrFovf& fov, int side, const XrPosef& grip, int percent);
  // 4x MSAA for a framebuffer that renders into `texture` (GL_EXT_multisampled_render_to_texture: resolved on the
  // tile, no extra pass): attaches it to the bound framebuffer and gives `depth` multisampled storage. False without
  // the extension (then attach and allocate as usual).
  bool AttachMultisampled(GLuint texture, GLuint depth, int w, int h);

 private:
  struct Mesh { GLuint vao = 0, vbo = 0, ibo = 0, tex = 0; GLsizei count = 0; };
  GLuint room_ = 0, veil_ = 0, ray_ = 0, model_ = 0, battery_ = 0, vao_ = 0;
  const struct BatteryStrip* strip_ = nullptr;   // the loaded controllers'
  Mesh mesh_[2];
  float aniso_ = 0;   // GL_EXT_texture_filter_anisotropic's limit, 0 without it
  void (*rbo_ms_)(GLenum, GLsizei, GLenum, GLsizei, GLsizei) = nullptr;   // glRenderbufferStorageMultisampleEXT
  void (*tex_ms_)(GLenum, GLenum, GLenum, GLuint, GLint, GLsizei) = nullptr;   // glFramebufferTexture2DMultisampleEXT
  static constexpr int kSkyWidth = 512, kSkyHeight = 256;   // the ribbons are soft: no more detail to keep
  GLuint sky_ = 0, sky_tex_ = 0, sky_fbo_ = 0;
};
