// Headset side of the NewLink control channel (../../src/nl_control.h): hears the PCs that run the NewLink app,
// asks the chosen one (by default the last PC used) to connect, pairs with it (a code shown on the panel) or checks
// that it is paired, and sends it the panel's requests.
#pragma once
#include <array>
#include <atomic>
#include <cstdint>
#include <chrono>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "../../src/nl_control.h"
#include "pairing.h"
#include "update.h"

// A newer version of this app on the PC, up to Android's installer. Shared with java/.../Update.java.
enum UpdateState { kNoUpdate = 0, kUpdateOffered = 1, kUpdateDownloading = 2, kUpdateReady = 3, kUpdateInstalling = 4,
                   kUpdateNotAllowed = 5, kUpdateFailed = 6, kUpdateRefused = 7, kUpdateOtherKey = 8 };

class Control {
 public:
  using Id = std::array<uint8_t, 16>;
  struct Pc {
    Id id{};
    std::string name;
    uint32_t flags = 0;
    int64_t last_seen_ns = 0;
    bool last_used = false;   // the PC the headset reconnects to by itself
    bool away = false;        // not heard here: found at its address
    bool lan = false;         // away, but that address is of the local network
  };
  struct Snapshot {
    std::vector<Pc> pcs;      // heard during the last few seconds, last used first; then those with an Internet address
    bool has_last = false;    // a PC was used before
    std::string last_name;
    Pc wanted;                // the PC being connected to (id all zero: none)
    bool wanting = false;
    int link = 0;             // nlc::Link of the PC connected, 0: none
    int link_mode = 0;        // the nlc::Link the user allows, 0: automatic
    bool remote = false;      // calling the wanted PC over the Internet, or connected to it that way
    bool connected = false;   // connected to a paired PC
    std::string connected_name;
    // A PC that is not paired yet asked to pair: the code to type in NewLink on that PC.
    bool pairing = false;
    std::string pairing_code;
    std::string pairing_pc;
    bool pairing_wrong = false;   // the last code typed on the PC was wrong
    // An address the user typed (CallAddress).
    enum Call { kNoCall, kCalling, kCallCode /* pairing, above */, kUnreachable, kRefused } call = kNoCall;
    std::string call_host;
    bool lan = false;         // the call, or the PC wanted, is at an address of the local network
    uint32_t flags = 0;       // PcFlags of the connected PC
    int64_t steamvr_closed_ns = 0;   // when SteamVR closed on the PC, 0 while it runs or once something else is asked
    int launch_target = 0;    // last Launch sent, 0 when none is waiting
    int launch_result = -1;   // its nlc::Result, -1 while waiting
    int64_t launch_ns = 0;
    struct Game {
      uint32_t id;
      std::string name;
      std::shared_ptr<const std::vector<uint8_t>> cover;   // JPEG, once whole; null: none (yet)
    };
    std::vector<Game> library;   // the PC's Library (OpenXR games on NewLink's runtime)
    bool has_lib_settings = false;   // the PC sent the Library's render settings
    nlc::LibrarySettings lib_settings{};
    int update = kNoUpdate;       // UpdateState
    int update_percent = 0;
    std::string update_version;
  };

  ~Control() { Stop(); }
  // files_dir: the app's private directory (headset id and last PC are kept there).
  void Start(const std::string& files_dir, const std::string& headset_name);
  void Stop();
  Snapshot Get();
  void Choose(const Id& id);    // connect to this PC (becomes the last PC once connected)
  void CallAddress(const std::string& host);   // a PC at this Internet address: known, or to be paired
  void SetLinkMode(int mode);   // nlc::Link; leaves a connection made another way
  // The way to the PC while its SteamVR runs, 0 when unknown: a stream made another way is dropped and comes back on it.
  int driver_link() const { return driver_link_; }
  void ShowList();              // stop waiting for the last PC (the user wants another one)
  bool Launch(uint32_t target);
  void ClearLaunch();   // nothing waited for any more: the VR view shows its home again
  bool LaunchGame(uint32_t id);   // a Library game; its answer comes as launch_target nlc::kGame
  void QuitGame();
  void SetLibrarySettings(const nlc::LibrarySettings& s);   // kept here at once, sent to the PC
  // What this headset is and can do, sent to the PC after Hello (and now, when a PC is connected).
  void SetCapabilities(const nlc::Capabilities& c);
  void StartUpdate();              // asks the PC for the version it offered; kUpdateReady once it is whole
  void SetUpdateState(int state);  // what became of its installation (shared.h, FollowUpdate)
  std::string UpdatePath() const { return dir_ + "/update.apk"; }
  // The headset's state and stream statistics, sent when a PC is connected (dropped otherwise). Both activities send
  // them once a second; while the immersive one (vr = true) does, the window's are dropped: they would tell the PC
  // that nothing streams.
  void SendTelemetry(const nlc::Telemetry& t, bool vr = false);

 private:
  void UdpLoop();
  void SetLinkModeLocked(int mode);
  bool LinkAllowed(int link) const;
  bool Near(const Id& id) const;   // under mu_: whether the wanted PC may be joined this way
  void SetFlags(uint32_t flags);   // under mu_
  void NoteDriverLink() { driver_link_ = authed_ && (flags_ & nlc::kSteamVrRunning) ? client_link_ : 0; }   // under mu_
  void FollowRemote();   // calls the wanted PC over the Internet while it is not heard here (links.h)
  void FollowCall();     // the address the user typed
  void LoadRemote();
  void SaveRemote();     // under mu_
  void TcpLoop();
  std::chrono::steady_clock::time_point vr_telemetry_{};   // last telemetry of the immersive activity, under mu_
  void Serve(int c);
  bool SendLocked(uint8_t type, const void* data, size_t size);
  void CloseLocked(const char* why);
  void SaveLast();
  // Under mu_: pairing and authentication messages (nl_control.h, kAuth .. kPairResult). False: close.
  bool OnSecurity(uint8_t type, const uint8_t* data, size_t size);
  void NewCode();
  void Authorized();

  std::string dir_, name_;
  Id headset_id_{};
  std::mutex mu_;
  std::vector<Pc> pcs_;
  bool has_last_ = false;
  Id last_id_{};
  std::string last_name_;
  bool wanting_ = false;
  Id wanted_{};
  int client_ = -1;             // under mu_
  const char* closed_why_ = nullptr;   // why this side closed it, if it did
  int client_link_ = 0;         // nlc::Link of client_
  int link_mode_ = 0;
  std::atomic<int> driver_link_{0};
  int64_t wired_seen_ns_ = 0;   // the wanted PC heard over a cable
  int64_t wanting_ns_ = 0;      // since when wanted_ is waited for
  std::map<Id, nlc::Remote> remotes_;   // where the paired PCs are found away from home
  bool remote_on_ = false;
  int64_t calling_ns_ = 0;      // since when the Internet call has no answer
  Id remote_id_{};
  Snapshot::Call call_ = Snapshot::kNoCall;
  bool call_new_ = false, call_open_ = false;   // to be started; started and not stopped yet (UdpLoop's thread)
  std::string call_host_, call_code_;
  bool call_wrong_ = false;
  bool authed_ = false;         // the PC on client_ proved it is paired
  Id pc_id_{};                  // the PC on client_
  uint8_t pc_nonce_[16] = {}, hs_nonce_[16] = {};
  std::string code_;            // shown while pairing
  int tries_ = 0;
  bool wrong_ = false;
  std::string connected_name_;
  uint32_t flags_ = 0;
  int64_t steamvr_closed_ns_ = 0;
  nlc::Capabilities caps_{};
  bool have_caps_ = false;
  int launch_target_ = 0, launch_result_ = -1;
  int64_t launch_ns_ = 0;
  std::vector<Snapshot::Game> library_;
  bool has_lib_settings_ = false;
  nlc::LibrarySettings lib_settings_{};
  int update_ = kNoUpdate;
  nlc::UpdateOffer offer_{};
  UpdateFile update_file_;
  std::map<uint32_t, std::vector<uint8_t>> covers_in_;   // covers still arriving, by game id
  std::atomic<bool> run_{false};
  std::atomic<int> udp_{-1}, listen_{-1};
  std::thread udp_thread_, tcp_thread_;
};
