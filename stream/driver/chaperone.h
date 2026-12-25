// The room NewLink gives SteamVR when it has none for NewLink's tracking universe: without one, SteamVR opens its Room
// Setup by itself. The headset already tracks from its own floor and draws its own boundary, so there is nothing to set up.
#pragma once
#include <cstdint>
#include <cstdlib>
#include <string>

namespace newlink {

// SteamVR's configuration folder: the first "config" entry of openvrpaths.vrpath (JSON, as UTF-16). "" when none.
inline std::wstring SteamVrConfigDir(const std::wstring& vrpaths) {
  size_t i = vrpaths.find(L"\"config\"");
  if (i == std::wstring::npos || (i = vrpaths.find(L'[', i)) == std::wstring::npos) return {};
  i = vrpaths.find_first_not_of(L" \t\r\n", i + 1);
  if (i == std::wstring::npos || vrpaths[i] != L'"') return {};
  std::wstring dir;
  for (i++; i < vrpaths.size() && vrpaths[i] != L'"'; i++) {
    if (vrpaths[i] != L'\\') { dir += vrpaths[i]; continue; }
    if (++i >= vrpaths.size()) break;
    if (vrpaths[i] != L'u') { dir += vrpaths[i]; continue; }   // paths only hold escaped backslashes and slashes
    dir += wchar_t(std::wcstoul(vrpaths.substr(i + 1, 4).c_str(), nullptr, 16));
    i += 4;
  }
  return dir;
}

// Whether chaperone_info.vrchap has a room for this universe (its ids are strings, "universeID" : "12").
inline bool HasUniverse(const std::string& vrchap, uint64_t id) {
  static const std::string kKey = "\"universeID\"";
  for (size_t i = 0; (i = vrchap.find(kKey, i)) != std::string::npos;) {
    i += kKey.size();
    const size_t d = vrchap.find_first_not_of(" \t\r\n:\"", i);
    if (d != std::string::npos && std::strtoull(vrchap.c_str() + d, nullptr, 10) == id) return true;
  }
  return false;
}

// A standing room in SteamVR's own format: the headset's floor and origin, the 1 m play area of a standing setup, and
// walls 15 m away, never seen (the headset shows its real boundary).
inline std::string StandingRoom(uint64_t id) {
  const int c[5][2] = {{-15, -15}, {-15, 15}, {15, 15}, {15, -15}, {-15, -15}};
  std::string walls;
  for (int w = 0; w < 4; w++) {
    auto corner = [&](int k, const char* y) {
      return "[" + std::to_string(c[k][0]) + "," + y + "," + std::to_string(c[k][1]) + "]";
    };
    walls += std::string(w ? "," : "") + "[" + corner(w, "0") + "," + corner(w, "2.5") + "," + corner(w + 1, "2.5") + "," +
             corner(w + 1, "0") + "]";
  }
  const std::string origin = "{\"translation\":[0,0,0],\"yaw\":0}";
  return "{\"jsonid\":\"chaperone_info\",\"version\":5,\"universes\":[{\"collision_bounds\":[" + walls +
         "],\"play_area\":[1,1],\"seated\":" + origin + ",\"standing\":" + origin + ",\"universeID\":\"" +
         std::to_string(id) + "\"}]}";
}

}  // namespace newlink
