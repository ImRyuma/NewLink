// Checks the room the driver gives SteamVR when it has none (stream/driver/chaperone.h).
#include "../driver/chaperone.h"

#include <cstdio>

static int failed = 0;
static void Check(const char* what, bool ok) {
  std::printf("%s %s\n", ok ? "ok  " : "FAIL", what);
  failed += !ok;
}

int main() {
  using namespace newlink;
  Check("config folder", SteamVrConfigDir(L"{ \"config\" : \n [\n \"C:\\\\Steam\\\\config/\"\n ], \"log\" : [\"x\"] }") ==
                             L"C:\\Steam\\config/");
  Check("escaped letter", SteamVrConfigDir(L"{\"config\":[\"D:/J\\u00e9r/\"]}") == L"D:/J\u00e9r/");
  Check("no config folder", SteamVrConfigDir(L"{\"config\":[],\"log\":[\"x\"]}").empty() && SteamVrConfigDir(L"").empty());
  const std::string file = "{ \"universes\" : [ { \"universeID\" : \"2\" }, { \"universeID\" : \"1740774239\" } ] }";
  Check("other rooms only", !HasUniverse(file, 12) && !HasUniverse(file, 1740774) && !HasUniverse("", 12));
  Check("room found", HasUniverse(file, 2) && HasUniverse(file, 1740774239));
  Check("our room is found in what we give", HasUniverse(StandingRoom(12), 12));
  std::printf("%s\n", StandingRoom(12).c_str());
  return failed ? 1 : 0;
}
