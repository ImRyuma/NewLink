// The headset's 2D panel: PC list, home screen (what to start) and the menu shown over a game. Drawn with Android's
// Canvas through JNI (system fonts, any language) into a texture, shown by main.cpp as an OpenXR quad layer and
// pointed at with a controller ray.
#pragma once
#include <GLES3/gl3.h>
#include <jni.h>

#include <map>
#include <string>
#include <vector>

#include "control.h"
#include "keyboard.h"
#include "menu_settings.h"
#include "performance.h"

struct PanelModel {
  Control::Snapshot ctl;
  bool streaming = false;     // the PC's picture is shown
  bool menu_open = false;     // menu over the game
  bool window = false;        // drawn in the floating window (home screen and, in desktop mode, its top bar)
  bool usb_sharing = false;   // the headset has Android's USB network sharing screen (links.h)
  bool vr_home = false;       // the VR view is also the home (no floating window: VrHome())
  bool vr_activity = false;   // drawn in the immersive SteamVR activity (waiting screen and menu over the game)
  bool stream_on = false;     // the stream connection is open (SteamVR or the desktop was picked)
  bool desktop = false;       // desktop mode: the PC's screen is shown (menu: screen, recentre, quit)
  int desktop_screen = 0, desktop_screens = 0;
  int desktop_size = 220;     // VR view ("Big screen"): width of the desktop's virtual screen, centimetres
  int eye_width = 0;
  float fps = 0, mbps = 0, decode_ms = 0;
  // The SteamVR menu's settings, kept on the headset (main.cpp, MenuSettings). -1: what the PC asks for.
  int sharpen = -1;              // percent
  int pc_sharpen = 100;          // the PC's choice, shown next to "Auto"
  bool sharpen_by_runtime = false;   // the headset's own filter sharpens instead (ours stays off)
  int color = -1;                // nl_protocol.h ColorMode: 0 natural, 1 vivid, 2 saturated
  int pc_color = 0;
  int volume = 100;              // the PC's sound on the headset, percent
  bool mic = true;               // the microphone goes to the PC
  bool mic_used = false;         // the PC asked for the microphone
  bool dimming_available = false;   // the runtime offers local dimming (Quest Pro)
  bool dimming = true;
  bool library_settings = false;   // the Library's settings screen is open (in place of its games)
  int library_page = 0;            // the Library's page of 12 games shown
  uint64_t features = 0;           // nlc::Feature: what this headset can do
  MenuSettings settings;           // for the Passthrough screen
};

struct PanelAction {
  enum Kind { kNone, kChoose, kShowList, kLaunchSteamVr, kLaunchLibrary, kResume, kLaunchDesktop,
              kQuitDesktop, kBackHome, kSelectScreen, kSharpen, kColor, kVolume, kMic,
              kDimming, kLaunchGame, kQuitGame, kLibrarySettings, kLibraryBack, kRenderSize, kLibBitrate,
              kLibAudio, kLibraryPage, kBigScreen, kScreenSize, kRecenter, kUsbSharing, kLinkMode, kCallAddress, kUpdate,
              kAddressPage, kAddressKey /* the panel's own: the keypad that enters a PC's address */,
              kSetting /* `setting` becomes `value`, and is saved */,
              kLinkPage /* the panel's own: opens or closes the connection screen */,
              kPassthroughPage /* the panel's own: opens or closes the Passthrough screen */,
              kKeyboard /* the panel's own: shows or hides the keyboard */, kKey } kind = kNone;
  Control::Id pc{};
  nlp::KeyPress key{};        // kKey: what goes to the PC
  int screen = 0;             // kSelectScreen: 0-based PC screen
  std::string text{};         // kCallAddress: the address
  int value = 0;              // kScreenSize: centimetres; kLibraryPage: the page; kLaunchGame: the game's id; kRenderSize: px per eye; kLibBitrate: Mb/s; kLibAudio: 1 on; kSharpen, kColor: the choice (-1: the PC's); kVolume: percent; kMic, kDimming: 1 on, 0 off; kLinkMode: nlc::Link
  int MenuSettings::*setting = nullptr;   // kSetting
};

class Panel {
 public:
  static constexpr int kWidth = 1280, kHeight = 800;   // pixels of the panel texture
  static constexpr float kMetersWide = 1.6f, kMetersHigh = 1.0f;
  static constexpr int kDesktopBar = 72;               // the window's bottom bar in desktop mode, panel pixels
  static constexpr int kKeyboard = 306;                // the keyboard's height, panel pixels

  // activity: for the app's resources (the logo); the panel works without it.
  bool Init(JNIEnv* env, jobject activity);
  void Shutdown();
  // Lays out the panel for this model, redraws it when something changed and handles a click at (u, v) (0..1 from the
  // top-left; negative when the ray misses). Returns what the user asked for.
  PanelAction Update(const PanelModel& m, float u, float v, bool click);
  // Draws the panel and the cursor into the bound framebuffer (the quad layer's swapchain image).
  // blend: over what is already drawn (the window's desktop bar, at the bottom; the rest of the panel transparent).
  void Draw(bool blend = false);
  void set_cursor(bool shown) { cursor_shown_ = shown; }
  // Desktop mode's keyboard, next to the bar: shown by the bar's button until it is pressed again or HideKeyboard.
  bool keyboard() const { return keyboard_open_; }
  void HideKeyboard();
  // The performance overlay, painted in the panel's top left corner while no menu needs it. True: it changed, to draw again.
  static constexpr int kPerfWide = 640, kPerfHigh = 440;
  bool UpdatePerformance(const perf::History& h);
  void DrawPerformance();
  int DesktopStrip() const { return kDesktopBar + (keyboard_open_ ? kKeyboard : 0); }   // both, panel pixels
  bool Hit(float u, float v) const;   // over a part of the panel that reacts

 private:
  struct Button {
    int x, y, w, h;
    PanelAction action;
    bool enabled;
  };
  void Paint();
  // Screens
  void PaintGameMenu();
  void PaintKeyboard(int y);
  void PaintLibrary();
  void PaintLibrarySettings();
  // − and + at the ends of a bar; pointing at the bar picks the value under it (one step per target). a: its action.
  void Slider(int x, int y, int w, int h, int value, int lo, int hi, int step, PanelAction a,
              const std::string& label, bool enabled = true);
  void PaintHome();
  void PaintLink();   // how the headset reaches the PC
  void PaintPerformance(const perf::History& h);
  void Sparkline(float x, float y, float w, float h, const std::vector<float>& values, float top);
  void PaintPassthrough();   // the real room: where it shows
  void LinkButton(int x, int y, int w, int h);
  std::string PcAndLink();
  void PaintPcList();
  void PaintAddress();
  // Painting (JNI)
  void Clear();
  void Rect(float x, float y, float w, float h, float r, uint32_t argb, float stroke = 0);
  // Rounded rectangle filled with a gradient from c0 to c1 (top to bottom, or left to right).
  // With `stroke`, only its outline, that wide.
  void Gradient(float x, float y, float w, float h, float r, uint32_t c0, uint32_t c1, bool horizontal = false,
                float stroke = 0);
  void Circle(float cx, float cy, float r, uint32_t argb);
  void Dots(float y);
  float Text(const std::string& s, float x, float y, float size, uint32_t argb, bool bold = false, int align = 0,
             float max_w = 0);
  int Wrap(const std::string& s, float x, float y, float size, float line_h, float max_w, uint32_t argb);
  float Measure(const std::string& s, float size, bool bold);
  // Building blocks shared by the screens.
  void BuildBackdrop();
  void Background();
  void Glass(float x, float y, float w, float h, float r, uint32_t fill);
  void Header(const std::string& title);                    // logo and title, top left
  void ConnectionChip(const std::string& pc, float right);  // green dot and the PC's name, ending at `right`
  void Footer();
  void ButtonAt(int x, int y, int w, int h, const std::string& label, PanelAction a, bool primary, bool enabled = true);
  // A row of choices side by side; the selected one is highlighted.
  void Choices(int x, int y, int w, int h, const std::vector<std::string>& labels, int selected,
               const std::vector<PanelAction>& actions, bool enabled = true);
  void Upload(int w = kWidth, int h = kHeight);
  // A Library game: its cover (or a question mark) and its name under it, clickable.
  void CoverAt(int x, int y, int w, int h, const Control::Snapshot::Game& g, PanelAction a, bool enabled);
  jobject CoverBitmap(const Control::Snapshot::Game& g, int w, int h);

  JNIEnv* env_ = nullptr;
  jobject bitmap_ = nullptr, canvas_ = nullptr, paint_ = nullptr, normal_ = nullptr, bold_ = nullptr, fill_ = nullptr,
          stroke_ = nullptr, clamp_ = nullptr, logo_ = nullptr,
          backdrop_ = nullptr;   // BitmapShader of the 3D view's background
  jclass gradient_class_ = nullptr;
  jmethodID erase_ = nullptr, draw_round_rect_ = nullptr, draw_text_ = nullptr, set_color_ = nullptr,
            set_text_size_ = nullptr, set_typeface_ = nullptr, set_style_ = nullptr, set_stroke_width_ = nullptr,
            measure_ = nullptr, gradient_ctor_ = nullptr, set_shader_ = nullptr, draw_circle_ = nullptr,
            draw_bitmap_ = nullptr, draw_lines_ = nullptr;
  jclass factory_ = nullptr, bitmap_class_ = nullptr;
  jmethodID decode_ = nullptr, scale_ = nullptr;
  // Decoded covers by game id, with the JPEG they came from (a new one is decoded again).
  struct Cover {
    const void* jpeg;
    jobject bitmap;
  };
  std::map<uint32_t, Cover> covers_;
  bool french_ = false;
  GLuint tex_ = 0, program_ = 0, vao_ = 0;
  // Layout of the current screen, and what was last painted (to repaint only on change).
  std::vector<Button> buttons_;
  std::string signature_, painted_;
  int hover_ = -1, painted_hover_ = -2;
  bool link_open_ = false;   // the connection screen is shown
  bool passthrough_open_ = false;   // the Passthrough screen is shown
  bool address_open_ = false;   // the keypad is shown in place of the PC list
  std::string address_;
  bool dots_ = false;   // the last paint drew the loading dots
  float cursor_u_ = -1, cursor_v_ = -1;
  bool cursor_shown_ = true;
  bool keyboard_open_ = false;
  Keyboard keyboard_;
  PanelModel model_;
};
