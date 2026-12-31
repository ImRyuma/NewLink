// Settings chosen in the headset's menus (panel.cpp, PaintGameMenu and PaintPassthrough), kept on the headset in the app's own
// files (menu-settings.txt, key=value lines). They change the picture and the sound on the headset only; -1 means
// "what NewLink on the PC asks for" (StreamConfig).
#pragma once
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

// Size in metres of the desktop's virtual screen for the size setting (centimetres) and the PC screen's pixels. The
// setting is the width; a portrait screen is instead as tall as a 16:9 one of that setting, so that it fits in view and
// the bar and keyboard under it stay where they are for a landscape one.
inline void DesktopMeters(int setting_cm, int px_wide, int px_high, float* wide, float* high) {
  *wide = float(setting_cm) / 100.0f;
  *high = *wide * 0.5625f;
  if (px_wide <= 0 || px_high <= 0) return;
  if (px_high > px_wide) *wide = *high * float(px_wide) / float(px_high);
  else *high = *wide * float(px_high) / float(px_wide);
}

struct MenuSettings {
  int sharpen = -1;   // our sharpening, percent
  int color = -1;     // nl_protocol.h ColorMode: 0 natural, 1 vivid, 2 saturated
  int volume = 100;   // the PC's sound on the headset, percent
  bool mic = true;    // the microphone goes to the PC (muted: silence is sent instead)
  bool dimming = true;   // local dimming, on headsets whose runtime offers it (XR_META_local_dimming)
  int desktop_size = 220;   // the desktop's virtual screen in the VR view, centimetres (DesktopMeters)
  int passthrough = 0;      // 1: the real room instead of NewLink's own around the panel and the desktop
  int key = 0;              // 1: a game's pixels near a key colour show the real room (chroma_key.h)
  int key_color = 120;      // its hue in degrees, or -1: black
  int key_tolerance = 40;   // percent
  int performance = 0;      // 1: the performance overlay over the game (performance.h)

  void Load(const std::string& path) {
    FILE* f = std::fopen(path.c_str(), "r");
    if (!f) return;
    char line[128];
    while (std::fgets(line, sizeof line, f)) {
      char* eq = std::strchr(line, '=');
      if (!eq) continue;
      *eq = 0;
      const int v = std::atoi(eq + 1);
      if (!std::strcmp(line, "sharpen")) sharpen = v < 0 ? -1 : std::min(100, v);
      else if (!std::strcmp(line, "color")) color = v < 0 || v > 2 ? -1 : v;
      else if (!std::strcmp(line, "volume")) volume = std::max(0, std::min(100, v));
      else if (!std::strcmp(line, "mic")) mic = v != 0;
      else if (!std::strcmp(line, "dimming")) dimming = v != 0;
      else if (!std::strcmp(line, "desktopSize")) desktop_size = std::max(140, std::min(400, v));
      else if (!std::strcmp(line, "passthrough")) passthrough = v != 0;
      else if (!std::strcmp(line, "key")) key = v != 0;
      else if (!std::strcmp(line, "keyColor")) key_color = std::max(-1, std::min(359, v));
      else if (!std::strcmp(line, "keyTolerance")) key_tolerance = std::max(5, std::min(100, v));
      else if (!std::strcmp(line, "performance")) performance = v != 0;
    }
    std::fclose(f);
  }

  // Written to a temporary file, then renamed: a crash never leaves half a file.
  bool Save(const std::string& path) const {
    const std::string tmp = path + ".tmp";
    FILE* f = std::fopen(tmp.c_str(), "w");
    if (!f) return false;
    std::fprintf(f, "sharpen=%d\ncolor=%d\nvolume=%d\nmic=%d\ndimming=%d\ndesktopSize=%d\n", sharpen, color, volume,
                 mic ? 1 : 0, dimming ? 1 : 0, desktop_size);
    std::fprintf(f, "passthrough=%d\nkey=%d\nkeyColor=%d\nkeyTolerance=%d\nperformance=%d\n", passthrough, key, key_color,
                 key_tolerance, performance);
    const bool ok = std::fclose(f) == 0;
    return ok && std::rename(tmp.c_str(), path.c_str()) == 0;
  }
};
