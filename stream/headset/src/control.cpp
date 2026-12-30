#include "control.h"
#include "links.h"
#include "shared.h"

#include "../../src/nl_auth.h"

#include <android/log.h>
#include <arpa/inet.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <sys/socket.h>
#include <unistd.h>

#include <cerrno>
#include <chrono>
#include <cstdio>
#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <ctime>

#define LOGI(...) __android_log_print(ANDROID_LOG_INFO, "NewLink", __VA_ARGS__)

namespace {

int64_t NowNs() {
  timespec ts;
  clock_gettime(CLOCK_MONOTONIC, &ts);
  return int64_t(ts.tv_sec) * 1000000000 + ts.tv_nsec;
}

bool RecvAll(int s, void* buf, size_t n) {
  uint8_t* p = static_cast<uint8_t*>(buf);
  while (n) {
    ssize_t r = recv(s, p, n, 0);
    if (r == 0) errno = 0;   // closed by the other side
    if (r <= 0) return false;
    p += r;
    n -= size_t(r);
  }
  return true;
}

std::string FixedString(const char* s, size_t n) { return std::string(s, strnlen(s, n)); }

constexpr int64_t kForgetNs = 5000000000;   // a PC not heard for 5 s leaves the list
constexpr int64_t kCableNs = 3000000000;    // a PC heard over a cable during the last 3 s is not joined over Wi-Fi
constexpr int64_t kCallNs = 15000000000;    // an Internet call without an answer for 15 s: the PC heard here is joined here

}  // namespace

void Control::Start(const std::string& files_dir, const std::string& headset_name) {
  dir_ = files_dir;
  name_ = headset_name;
  std::remove(UpdatePath().c_str());   // left by an update that ended this app
  // Headset identifier (created once) and the paired PCs.
  SharedPairing().Init(dir_);
  headset_id_ = SharedPairing().headset_id();
  // Last PC used: id (16 bytes) then its name.
  FILE* f;
  if ((f = std::fopen((dir_ + "/last_pc").c_str(), "rb"))) {
    char name[64] = {};
    if (std::fread(last_id_.data(), 1, 16, f) == 16) {
      size_t n = std::fread(name, 1, sizeof name - 1, f);
      last_name_.assign(name, n);
      has_last_ = true;
    }
    std::fclose(f);
  }
  if (has_last_) {
    wanting_ = true;    // reconnect to it as soon as it is heard
    wanted_ = last_id_;
    LOGI("control: reconnecting to the last PC (%s)", last_name_.c_str());
  }
  wanting_ns_ = NowNs();
  LoadRemote();
  if ((f = std::fopen((dir_ + "/link_mode").c_str(), "rb"))) {
    const int m = std::fgetc(f);
    if (m > 0 && m <= int(nlc::kLinkInternet)) link_mode_ = m;
    std::fclose(f);
  }
  run_ = true;
  udp_thread_ = std::thread(&Control::UdpLoop, this);
  tcp_thread_ = std::thread(&Control::TcpLoop, this);
}

void Control::Stop() {
  run_ = false;
  int u = udp_.exchange(-1), l = listen_.exchange(-1);
  if (u >= 0) { shutdown(u, SHUT_RDWR); close(u); }
  if (l >= 0) { shutdown(l, SHUT_RDWR); close(l); }
  {
    std::lock_guard<std::mutex> g(mu_);
    CloseLocked("the app ends");
  }
  if (udp_thread_.joinable()) udp_thread_.join();
  if (tcp_thread_.joinable()) tcp_thread_.join();
}

void Control::SaveLast() {  // under mu_
  FILE* f = std::fopen((dir_ + "/last_pc").c_str(), "wb");
  if (!f) return;
  std::fwrite(last_id_.data(), 1, 16, f);
  std::fwrite(last_name_.data(), 1, last_name_.size(), f);
  std::fclose(f);
}

void Control::LoadRemote() {
  FILE* f = std::fopen((dir_ + "/remote_pcs").c_str(), "rb");
  if (!f) return;
  Id id;
  nlc::Remote r;
  while (std::fread(id.data(), 1, 16, f) == 16 && std::fread(&r, sizeof r, 1, f) == 1) remotes_[id] = r;
  std::fclose(f);
}

void Control::SaveRemote() {
  FILE* f = std::fopen((dir_ + "/remote_pcs").c_str(), "wb");
  if (!f) return;
  for (auto& [id, r] : remotes_) {
    std::fwrite(id.data(), 1, 16, f);
    std::fwrite(&r, sizeof r, 1, f);
  }
  std::fclose(f);
}

bool Control::LinkAllowed(int link) const {
  if (!link_mode_ || link == link_mode_) return true;
  // Windows gives 192.168.137.x to its hotspot and to any connection it shares (ICS), such as an access point plugged
  // into the PC: for the headset both are Wi-Fi.
  if (link_mode_ == int(nlc::kLinkWifi) && link == int(nlc::kLinkHotspot)) return true;
  if (link == int(nlc::kLinkInternet) && Near(wanted_)) return link_mode_ != int(nlc::kLinkUsb);   // called at an address of this network
  // The PC gives its Internet address over a local connection only: without one, or with one that no longer answers,
  // the Internet mode would wait forever next to the PC.
  return link_mode_ == int(nlc::kLinkInternet) &&
         (!remotes_.count(wanted_) || (remote_on_ && client_ < 0 && NowNs() - calling_ns_ > kCallNs));
}

// Whether this PC is known at an address of the local network, typed by the user. mu_ held.
bool Control::Near(const Id& id) const {
  const auto it = remotes_.find(id);
  return it != remotes_.end() && links::IsLocal(FixedString(it->second.host, sizeof it->second.host));
}

void Control::SetLinkMode(int mode) {
  std::lock_guard<std::mutex> g(mu_);
  SetLinkModeLocked(mode);
}

void Control::SetLinkModeLocked(int mode) {
  if (mode < 0 || mode > int(nlc::kLinkInternet) || mode == link_mode_) return;
  link_mode_ = mode;
  if (FILE* f = std::fopen((dir_ + "/link_mode").c_str(), "wb")) {
    std::fputc(mode, f);
    std::fclose(f);
  }
  const uint32_t v = uint32_t(mode);
  if (authed_) SendLocked(nlc::kLinkMode, &v, sizeof v);
  LOGI("control: link mode %d, connected over %d", mode, client_ >= 0 ? client_link_ : 0);
  if (!LinkAllowed(client_link_)) CloseLocked("this link is not allowed any more");
}

void Control::FollowRemote() {
  bool start = false, stop = false;
  Id id;
  nlc::Remote r{};
  Pairing::Key key;
  {
    std::lock_guard<std::mutex> g(mu_);
    const int64_t now = NowNs();
    bool heard = false;
    for (auto& p : pcs_) heard |= p.id == wanted_ && now - p.last_seen_ns < kForgetNs;
    const auto it = remotes_.find(wanted_);
    // A connection that works stays, even back home: the next one is made over the local network.
    const bool only = link_mode_ == int(nlc::kLinkInternet);
    const bool away = only || ((!link_mode_ || (Near(wanted_) && link_mode_ != int(nlc::kLinkUsb))) && now - wanting_ns_ > kForgetNs && (!heard || (remote_on_ && client_ >= 0)));
    const bool here = client_ >= 0 && client_link_ != int(nlc::kLinkInternet);   // the next call takes the address given here
    const bool want = wanting_ && it != remotes_.end() && away && !here && SharedPairing().Find(wanted_, &key);
    stop = remote_on_ && (!want || remote_id_ != wanted_);
    start = want && !remote_on_ && client_ < 0;
    if (stop) remote_on_ = false;
    if (start) {
      remote_on_ = true;
      calling_ns_ = now;
      remote_id_ = id = wanted_;
      r = it->second;
    }
  }
  if (stop) links::StopRemote();
  if (start) {
    LOGI("control: the PC is not heard on this network, calling its address");
    links::StartRemote(FixedString(r.host, sizeof r.host), r.port, headset_id_.data(), key.data(), r.fingerprint);
  }
}

void Control::CallAddress(const std::string& host) {
  std::lock_guard<std::mutex> g(mu_);
  wanting_ = false;
  CloseLocked("another address is called");
  call_host_ = host;
  call_ = Snapshot::kCalling;
  call_new_ = true;
}

void Control::FollowCall() {
  bool start = false, stop = false;
  std::string host;
  {
    std::lock_guard<std::mutex> g(mu_);
    start = call_new_;
    stop = call_open_ && call_ != Snapshot::kCalling && call_ != Snapshot::kCallCode;   // ended, or left by the user
    if (!start && !stop && !call_open_) return;
    call_new_ = false;
    call_open_ = !stop;
    host = call_host_;
  }
  if (start) links::StartCall(host, nlc::kRemotePort, headset_id_.data(), name_, SharedPairing().Keys());
  else if (stop) links::StartCall("", 0, headset_id_.data(), "", {});
  if (start || stop) return;

  const std::string state = links::CallState();
  std::lock_guard<std::mutex> g(mu_);
  if (call_new_ || (call_ != Snapshot::kCalling && call_ != Snapshot::kCallCode)) return;   // the user moved on meanwhile
  if (state == "unreachable") call_ = Snapshot::kUnreachable;
  else if (state == "refused") call_ = Snapshot::kRefused;
  else if (state.rfind("code ", 0) == 0 || state.rfind("wrong ", 0) == 0) {
    call_ = Snapshot::kCallCode;
    call_wrong_ = state[0] == 'w';
    call_code_ = state.substr(state.size() - 6);
  } else if (state.rfind("done ", 0) == 0 && state.size() >= 167) {   // "done " id " " key " " fingerprint " " name
    auto bytes = [&](size_t at, uint8_t* out, size_t n) {
      for (size_t i = 0; i < n; i++) out[i] = uint8_t(std::strtoul(state.substr(at + 2 * i, 2).c_str(), nullptr, 16));
    };
    Id id;
    Pairing::Key key;
    nlc::Remote r{};
    bytes(5, id.data(), 16);
    bytes(38, key.data(), 32);
    bytes(103, r.fingerprint, 32);
    r.port = nlc::kRemotePort;
    std::strncpy(r.host, call_host_.c_str(), sizeof r.host - 1);
    if (state.size() > 168) SharedPairing().Store(id, key, state.substr(168));
    remotes_[id] = r;
    SaveRemote();
    call_ = Snapshot::kNoCall;
    wanting_ = true;
    wanted_ = id;
    wanting_ns_ = NowNs() - kForgetNs - 1;   // not heard here for long enough: called at once
    if (link_mode_ && link_mode_ != int(nlc::kLinkInternet) && !(Near(id) && link_mode_ != int(nlc::kLinkUsb)))
      SetLinkModeLocked(nlc::kLinkAuto);
    LOGI("control: the address answers, %s", state.size() > 168 ? "paired" : "a PC paired already");
  }
}

Control::Snapshot Control::Get() {
  std::lock_guard<std::mutex> g(mu_);
  Snapshot s;
  int64_t now = NowNs();
  for (auto& p : pcs_) {
    if (now - p.last_seen_ns > kForgetNs) continue;
    Pc c = p;
    c.last_used = has_last_ && p.id == last_id_;
    if (c.last_used) s.pcs.insert(s.pcs.begin(), c);
    else s.pcs.push_back(c);
  }
  for (auto& [id, r] : remotes_) {
    Pc c;
    c.id = id;
    c.name = SharedPairing().Name(id);
    c.away = true;
    c.lan = Near(id);
    c.last_used = has_last_ && id == last_id_;
    if (!c.name.empty() && std::none_of(s.pcs.begin(), s.pcs.end(), [&](const Pc& p) { return p.id == c.id; })) s.pcs.push_back(c);
  }
  s.has_last = has_last_;
  s.last_name = last_name_;
  s.wanting = wanting_;
  s.wanted.id = wanted_;
  for (auto& p : pcs_)
    if (p.id == wanted_) s.wanted = p;
  if (wanting_ && s.wanted.name.empty() && has_last_ && wanted_ == last_id_) s.wanted.name = last_name_;
  if (wanting_ && s.wanted.name.empty()) s.wanted.name = SharedPairing().Name(wanted_);
  s.link = client_ >= 0 && authed_ ? client_link_ : 0;
  if (s.link == int(nlc::kLinkInternet) && Near(pc_id_)) s.link = int(nlc::kLinkWifi);
  s.lan = call_ == Snapshot::kNoCall ? Near(wanted_) : links::IsLocal(call_host_);
  s.link_mode = link_mode_;
  s.remote = remote_on_;
  s.connected = client_ >= 0 && authed_;
  s.connected_name = connected_name_;
  s.pairing = client_ >= 0 && !authed_ && !code_.empty();
  if (s.pairing) {
    s.pairing_code = code_;
    s.pairing_pc = connected_name_;
    s.pairing_wrong = wrong_;
  }
  s.call = call_;
  s.call_host = call_host_;
  if (call_ == Snapshot::kCallCode) {
    s.pairing = true;
    s.pairing_code = call_code_;
    s.pairing_pc = call_host_;
    s.pairing_wrong = call_wrong_;
  }
  s.flags = flags_;
  s.steamvr_closed_ns = steamvr_closed_ns_;
  s.launch_target = launch_target_;
  s.launch_result = launch_result_;
  s.launch_ns = launch_ns_;
  s.library = library_;
  s.has_lib_settings = has_lib_settings_;
  s.lib_settings = lib_settings_;
  s.update = update_;
  s.update_percent = update_file_.percent();
  s.update_version = FixedString(offer_.version, sizeof offer_.version);
  return s;
}

void Control::Choose(const Id& id) {
  std::lock_guard<std::mutex> g(mu_);
  if (client_ >= 0 && wanting_ && wanted_ == id) return;
  CloseLocked("another PC was chosen");
  call_ = Snapshot::kNoCall;
  wanting_ = true;
  wanted_ = id;
  wanting_ns_ = NowNs();
}

void Control::ShowList() {
  std::lock_guard<std::mutex> g(mu_);
  call_ = Snapshot::kNoCall;
  wanting_ = false;
  CloseLocked("back to the list");
}

// The end of Android's log for this app (it can read no other's): NewLink's lines and any error.
static std::string OwnLog() {
  constexpr size_t kKept = 256 << 10;
  std::string s;
  FILE* p = popen("logcat -d -v time NewLink:V '*:E' 2>/dev/null", "r");
  if (!p) return s;
  char b[4096];
  for (size_t n; (n = fread(b, 1, sizeof b, p)) > 0;) {
    s.append(b, n);
    if (s.size() > 2 * kKept) s.erase(0, s.size() - kKept);
  }
  pclose(p);
  if (s.size() > kKept) s.erase(0, s.size() - kKept);
  return s;
}

// Ends the connection; Serve says why. Under mu_.
void Control::CloseLocked(const char* why) {
  if (client_ < 0) return;
  closed_why_ = why;
  shutdown(client_, SHUT_RDWR);
}

bool Control::SendLocked(uint8_t type, const void* data, size_t size) {
  if (client_ < 0) return false;
  uint8_t m[5 + nlc::kMaxPayload];
  if (size > nlc::kMaxPayload) return false;
  m[0] = type;
  uint32_t n = uint32_t(size);
  std::memcpy(m + 1, &n, 4);
  if (size) std::memcpy(m + 5, data, size);
  return send(client_, m, 5 + size, MSG_NOSIGNAL) == ssize_t(5 + size);
}

void Control::SetCapabilities(const nlc::Capabilities& c) {
  std::lock_guard<std::mutex> g(mu_);
  caps_ = c;
  have_caps_ = true;
  if (authed_) SendLocked(nlc::kCapabilities, &caps_, sizeof caps_);
}

void Control::SendTelemetry(const nlc::Telemetry& t, bool vr) {
  std::lock_guard<std::mutex> g(mu_);
  const auto now = std::chrono::steady_clock::now();
  if (vr) vr_telemetry_ = now;
  else if (now - vr_telemetry_ < std::chrono::seconds(3)) return;
  if (authed_) SendLocked(nlc::kTelemetry, &t, sizeof t);
}

bool Control::Launch(uint32_t target) {
  std::lock_guard<std::mutex> g(mu_);
  nlc::Launch l{target};
  if (!authed_ || !SendLocked(nlc::kLaunch, &l, sizeof l)) return false;
  launch_target_ = int(target);
  steamvr_closed_ns_ = 0;
  launch_result_ = -1;
  launch_ns_ = NowNs();
  LOGI("control: asked the PC to start target %u", target);
  return true;
}

void Control::SetFlags(uint32_t flags) {
  if (flags & nlc::kSteamVrRunning) steamvr_closed_ns_ = 0;
  else if (flags_ & nlc::kSteamVrRunning) steamvr_closed_ns_ = NowNs();
  flags_ = flags;
}

void Control::ClearLaunch() {
  std::lock_guard<std::mutex> g(mu_);
  launch_target_ = 0;
  launch_result_ = -1;
}

bool Control::LaunchGame(uint32_t id) {
  std::lock_guard<std::mutex> g(mu_);
  nlc::LaunchGame l{id};
  if (!authed_ || !SendLocked(nlc::kLaunchGame, &l, sizeof l)) return false;
  launch_target_ = nlc::kGame;
  steamvr_closed_ns_ = 0;
  launch_result_ = -1;
  launch_ns_ = NowNs();
  LOGI("control: asked the PC to start game %u", id);
  return true;
}

void Control::SetLibrarySettings(const nlc::LibrarySettings& s) {
  std::lock_guard<std::mutex> g(mu_);
  lib_settings_ = s;
  if (authed_) SendLocked(nlc::kLibrarySettings, &s, sizeof s);
}

void Control::StartUpdate() {
  std::lock_guard<std::mutex> g(mu_);
  if (!authed_ || update_ == kNoUpdate || update_ == kUpdateDownloading) return;
  update_ = update_file_.Begin(offer_, UpdatePath()) && SendLocked(nlc::kUpdateRequest, nullptr, 0) ? kUpdateDownloading : kUpdateFailed;
  LOGI("control: asked the PC for version %u of this app", offer_.version_code);
}

void Control::SetUpdateState(int state) {
  std::lock_guard<std::mutex> g(mu_);
  update_ = state;
}

void Control::QuitGame() {
  std::lock_guard<std::mutex> g(mu_);
  if (authed_) SendLocked(nlc::kQuitGame, nullptr, 0);
  if (launch_target_ == nlc::kGame) launch_target_ = nlc::kLibrary;   // not "starting" any more
}

void Control::UdpLoop() {
  int s = socket(AF_INET, SOCK_DGRAM, 0);
  int one = 1;
  setsockopt(s, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
  setsockopt(s, SOL_SOCKET, SO_BROADCAST, &one, sizeof one);
  timeval tv{0, 200000};
  setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
  sockaddr_in addr{};
  addr.sin_family = AF_INET;
  addr.sin_port = htons(nlc::kPcAnnouncePort);
  addr.sin_addr.s_addr = INADDR_ANY;
  if (bind(s, reinterpret_cast<sockaddr*>(&addr), sizeof addr) != 0) {
    LOGI("control: cannot listen on UDP %d", nlc::kPcAnnouncePort);
    close(s);
    return;
  }
  udp_ = s;
  int64_t last_request_ns = 0, last_keepalive_ns = 0;
  while (run_) {
    FollowRemote();
    FollowCall();
    nlc::PcAnnounce a;
    sockaddr_in from{};
    socklen_t fl = sizeof from;
    ssize_t n = recvfrom(s, &a, sizeof a, 0, reinterpret_cast<sockaddr*>(&from), &fl);
    int64_t now = NowNs();
    std::lock_guard<std::mutex> g(mu_);
    if (client_ >= 0 && now - last_keepalive_ns > 2000000000) {
      last_keepalive_ns = now;
      SendLocked(nlc::kKeepAlive, nullptr, 0);
    }
    if (n < ssize_t(sizeof a) || a.magic != nlc::kPcMagic || a.version != nlc::kVersion) continue;
    Id id;
    std::memcpy(id.data(), a.pc_id, 16);
    // PCs gone for a while leave the list, which Get copies at every frame the panel shows.
    for (size_t i = pcs_.size(); i-- > 0;)
      if (now - pcs_[i].last_seen_ns > kForgetNs) pcs_.erase(pcs_.begin() + long(i));
    Pc* pc = nullptr;
    for (auto& p : pcs_)
      if (p.id == id) pc = &p;
    if (!pc) {
      pcs_.push_back({});
      pc = &pcs_.back();
      pc->id = id;
    }
    pc->name = FixedString(a.name, sizeof a.name);
    pc->flags = a.flags;
    pc->last_seen_ns = now;
    if (!wanting_ || id != wanted_) continue;
    const int link = links::LinkOf(from.sin_addr);
    if (!LinkAllowed(link)) continue;
    const bool wired = link == int(nlc::kLinkUsb);
    if (wired) wired_seen_ns_ = now;
    // The cable is preferred: a Wi-Fi connection moves to it, unless SteamVR or a game runs on it.
    if (wired && client_ >= 0 && authed_ && client_link_ != link && !(flags_ & (nlc::kSteamVrRunning | nlc::kGameRunning))) {
      LOGI("control: %s is there over a cable, leaving the other connection", pc->name.c_str());
      CloseLocked("a cable is there");
    }
    if (client_ < 0 && (wired || link_mode_ || now - wired_seen_ns_ > kCableNs) && now - last_request_ns > 1000000000) {
      last_request_ns = now;
      nlc::ConnectRequest r{};
      r.magic = nlc::kHeadsetMagic;
      r.version = nlc::kVersion;
      r.control_port = nlc::kControlPort;
      std::memcpy(r.pc_id, id.data(), 16);
      std::memcpy(r.headset_id, headset_id_.data(), 16);
      std::strncpy(r.name, name_.c_str(), sizeof r.name - 1);
      r.link = wired ? 1 : 0;
      sendto(s, &r, sizeof r, 0, reinterpret_cast<sockaddr*>(&from), fl);
    }
  }
  close(s);
  links::StopRemote();
}

void Control::TcpLoop() {
  int l = socket(AF_INET, SOCK_STREAM, 0);
  int one = 1;
  setsockopt(l, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
  sockaddr_in addr{};
  addr.sin_family = AF_INET;
  addr.sin_port = htons(nlc::kControlPort);
  addr.sin_addr.s_addr = INADDR_ANY;
  if (bind(l, reinterpret_cast<sockaddr*>(&addr), sizeof addr) != 0 || listen(l, 2) != 0) {
    LOGI("control: cannot listen on TCP %d", nlc::kControlPort);
    close(l);
    return;
  }
  listen_ = l;
  while (run_) {
    int c = accept(l, nullptr, nullptr);
    if (c < 0) continue;
    Serve(c);
    close(c);
  }
}

void Control::Serve(int c) {
  int one = 1;
  setsockopt(c, IPPROTO_TCP, TCP_NODELAY, &one, sizeof one);
  timeval tv{10, 0};   // the PC sends a keep-alive every 2 s
  setsockopt(c, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
  setsockopt(c, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof tv);
  uint8_t head[5];
  nlc::Hello h;
  uint32_t n = 0;
  if (!RecvAll(c, head, 5)) return;
  std::memcpy(&n, head + 1, 4);
  if (head[0] != nlc::kHello || n < sizeof h || n > nlc::kMaxPayload) return;
  std::vector<uint8_t> buf(n);
  if (!RecvAll(c, buf.data(), n)) return;
  std::memcpy(&h, buf.data(), sizeof h);
  Id id;
  std::memcpy(id.data(), h.pc_id, 16);
  {
    std::lock_guard<std::mutex> g(mu_);
    if (!wanting_ || id != wanted_ || client_ >= 0) {
      LOGI("control: refused a PC that was not asked for");
      return;
    }
    client_ = c;
    closed_why_ = nullptr;
    sockaddr_in peer{};
    socklen_t pl = sizeof peer;
    client_link_ = getpeername(c, reinterpret_cast<sockaddr*>(&peer), &pl) == 0 ? links::LinkOf(peer.sin_addr) : 0;
    authed_ = false;
    Pairing::Random(hs_nonce_, 16);   // an AuthConfirm recorded on an earlier connection proves nothing on this one
    code_.clear();
    pc_id_ = id;
    connected_name_ = FixedString(h.name, sizeof h.name);
    SetFlags(h.flags);
    launch_target_ = 0;
    launch_result_ = -1;
    library_.clear();
    covers_in_.clear();
    has_lib_settings_ = false;
  }
  LOGI("control: connected to %s, checking the pairing", connected_name_.c_str());
  const int64_t since = NowNs();
  std::string why = "the pairing check failed";   // the only way out below that does not say
  const auto lost = [&] { why = errno == 0 ? "closed by the PC" : errno == EAGAIN ? "nothing heard for 10 s" : std::strerror(errno); };
  for (;;) {
    if (!RecvAll(c, head, 5)) { lost(); break; }
    std::memcpy(&n, head + 1, 4);
    if (n > nlc::kMaxPayload) { why = "message too long"; break; }
    buf.resize(n);
    if (n && !RecvAll(c, buf.data(), n)) { lost(); break; }
    if (head[0] == nlc::kLogRequest && authed_) {
      const std::string log = OwnLog();   // read without the lock, which the display takes
      for (size_t at = 0;; at += nlc::kMaxPayload) {
        const size_t len = at < log.size() ? std::min<size_t>(log.size() - at, nlc::kMaxPayload) : 0;
        std::lock_guard<std::mutex> g(mu_);
        if (!SendLocked(nlc::kLogData, log.data() + std::min(at, log.size()), len) || !len) break;
      }
      continue;
    }
    std::lock_guard<std::mutex> g(mu_);
    if (head[0] >= nlc::kAuth && head[0] <= nlc::kPairResult) {
      if (!OnSecurity(head[0], buf.data(), n)) break;
    } else if (head[0] == nlc::kStatus && n >= sizeof(nlc::Status)) {
      const uint32_t was = flags_;
      uint32_t now;
      std::memcpy(&now, buf.data(), 4);
      SetFlags(now);
      NoteDriverLink();
      // The Library's game ended (quit or closed by itself): its launch is over, the list is free again.
      if ((was & nlc::kGameRunning) && !(flags_ & nlc::kGameRunning) && launch_target_ == nlc::kGame)
        launch_target_ = nlc::kLibrary;
    } else if (head[0] == nlc::kLaunchResult && n >= sizeof(nlc::LaunchResult)) {
      nlc::LaunchResult r;
      std::memcpy(&r, buf.data(), sizeof r);
      if (int(r.target) == launch_target_) launch_result_ = int(r.result);
      LOGI("control: target %u result %u", r.target, r.result);
    } else if (head[0] == nlc::kLibraryList && n >= sizeof(nlc::LibraryHeader)) {
      nlc::LibraryHeader lh;
      std::memcpy(&lh, buf.data(), sizeof lh);
      const uint32_t count = std::min<uint32_t>(lh.count, (n - sizeof lh) / sizeof(nlc::LibraryEntry));
      library_.clear();
      for (uint32_t i = 0; i < count; i++) {
        nlc::LibraryEntry e;
        std::memcpy(&e, buf.data() + sizeof lh + i * sizeof e, sizeof e);
        library_.push_back({e.id, FixedString(e.name, sizeof e.name), nullptr});
      }
      covers_in_.clear();
      LOGI("control: library of %u games", count);
    } else if (head[0] == nlc::kLinkMode && n >= 4 && authed_) {
      uint32_t v;
      std::memcpy(&v, buf.data(), 4);
      if (v <= nlc::kLinkInternet) SetLinkModeLocked(int(v));
    } else if (head[0] == nlc::kRemote && n >= sizeof(nlc::Remote) && authed_) {
      nlc::Remote r;
      std::memcpy(&r, buf.data(), sizeof r);
      r.host[sizeof r.host - 1] = 0;
      // The address of the local network the user typed, in use now, is not lost for the Internet one.
      if (client_link_ == int(nlc::kLinkInternet) && Near(pc_id_)) continue;
      if (r.port && r.host[0]) remotes_[pc_id_] = r;
      else remotes_.erase(pc_id_);
      SaveRemote();
      LOGI("control: remote access to %s %s", connected_name_.c_str(), r.port ? "on" : "off");
    } else if (head[0] == nlc::kUpdateOffer && n >= sizeof(nlc::UpdateOffer) && authed_) {
      nlc::UpdateOffer o;
      std::memcpy(&o, buf.data(), sizeof o);
      Pairing::Key key;
      // Not while one is on its way to the installer: the user may be confirming it.
      const bool busy = update_ == kUpdateDownloading || update_ == kUpdateReady || update_ == kUpdateInstalling;
      if (!busy && SharedPairing().Find(pc_id_, &key) && UpdateFile::Genuine(o, kAppVersionCode, key.data(), pc_nonce_, hs_nonce_)) {
        offer_ = o;
        update_ = kUpdateOffered;
        LOGI("control: %s has version %u of this app", connected_name_.c_str(), o.version_code);
      }
    } else if (head[0] == nlc::kUpdateData && update_ == kUpdateDownloading) {
      const auto r = update_file_.Add(buf.data(), n);
      if (r != UpdateFile::kMore) {
        update_ = r == UpdateFile::kDone ? kUpdateReady : kUpdateFailed;
        LOGI("control: the update %s", r == UpdateFile::kDone ? "is here" : "did not arrive whole");
      }
    } else if (head[0] == nlc::kLibrarySettings && n >= sizeof(nlc::LibrarySettings)) {
      std::memcpy(&lib_settings_, buf.data(), sizeof lib_settings_);
      has_lib_settings_ = true;
    } else if (head[0] == nlc::kLibraryCover && n > sizeof(nlc::LibraryCover)) {
      nlc::LibraryCover lc;
      std::memcpy(&lc, buf.data(), sizeof lc);
      const size_t len = n - sizeof lc;
      if (lc.total <= 1u << 20 && lc.offset + len <= lc.total) {   // a cover is ~10 KB; 1 MB at most
        auto& b = covers_in_[lc.id];
        b.resize(lc.total);
        std::memcpy(b.data() + lc.offset, buf.data() + sizeof lc, len);
        if (lc.offset + len == lc.total) {   // the pieces come in order: the last one completes it
          for (auto& g : library_)
            if (g.id == lc.id) g.cover = std::make_shared<const std::vector<uint8_t>>(std::move(b));
          covers_in_.erase(lc.id);
        }
      }
    }
  }
  std::lock_guard<std::mutex> g(mu_);
  client_ = -1;
  calling_ns_ = NowNs();
  authed_ = false;
  if (update_ == kUpdateDownloading) update_file_.Fail();
  if (update_ != kUpdateReady && update_ != kUpdateInstalling) update_ = kNoUpdate;   // offered again by the next connection
  NoteDriverLink();
  code_.clear();
  LOGI("control: disconnected from %s after %.1f s: %s", connected_name_.c_str(), double(NowNs() - since) / 1e9,
       closed_why_ ? closed_why_ : why.c_str());
}

void Control::NewCode() {   // under mu_
  uint32_t v;
  do Pairing::Random(reinterpret_cast<uint8_t*>(&v), sizeof v);
  while (v >= 4294000000u);   // a multiple of 10^6: every code equally likely
  char s[8];
  std::snprintf(s, sizeof s, "%06u", v % 1000000u);
  code_ = s;
  tries_ = 3;
  wrong_ = false;
  Pairing::Random(hs_nonce_, 16);
  LOGI("control: pairing with %s, code shown on the panel", connected_name_.c_str());
}

void Control::Authorized() {   // under mu_
  authed_ = true;
  code_.clear();
  if (!has_last_ || last_id_ != pc_id_ || last_name_ != connected_name_) {
    has_last_ = true;
    last_id_ = pc_id_;
    last_name_ = connected_name_;
    SaveLast();
  }
  if (have_caps_) SendLocked(nlc::kCapabilities, &caps_, sizeof caps_);
  const uint32_t mode = uint32_t(link_mode_);
  SendLocked(nlc::kLinkMode, &mode, sizeof mode);
  NoteDriverLink();
  LOGI("control: %s is paired", connected_name_.c_str());
}

bool Control::OnSecurity(uint8_t type, const uint8_t* data, size_t n) {
  Pairing::Key key;
  if (type == nlc::kAuth && n >= sizeof(nlc::Auth)) {
    std::memcpy(pc_nonce_, data, 16);
    Pairing::Random(hs_nonce_, 16);
    nlc::AuthReply r{};
    std::memcpy(r.nonce, hs_nonce_, 16);
    if (SharedPairing().Find(pc_id_, &key)) {
      r.result = nlc::kAuthOk;
      nla::Proof(key.data(), 32, "nlc-hs", pc_id_.data(), headset_id_.data(), pc_nonce_, hs_nonce_, r.mac);
    } else {
      r.result = nlc::kAuthUnknownPc;
      LOGI("control: %s thinks it is paired, this headset does not know it", connected_name_.c_str());
    }
    return SendLocked(nlc::kAuthReply, &r, sizeof r);
  }
  if (type == nlc::kAuthConfirm && n >= sizeof(nlc::AuthConfirm)) {
    uint8_t mac[32];
    if (!SharedPairing().Find(pc_id_, &key)) return false;
    nla::Proof(key.data(), 32, "nlc-pc", pc_id_.data(), headset_id_.data(), pc_nonce_, hs_nonce_, mac);
    if (!nla::Equal(mac, data, 32)) {
      LOGI("control: %s failed the pairing check", connected_name_.c_str());
      return false;
    }
    Authorized();
    return true;
  }
  if (type == nlc::kPairStart && n >= sizeof(nlc::PairStart)) {
    if (authed_) return true;
    // The PC asks for a code although this headset has its key: it was forgotten there ("Forget the headset"). The
    // key goes, which also closes a stream from that PC (net.cpp), so the code shows on the panel.
    if (SharedPairing().Find(pc_id_, nullptr)) {
      SharedPairing().Remove(pc_id_);
      LOGI("control: %s forgot this headset, its key is removed", connected_name_.c_str());
    }
    std::memcpy(pc_nonce_, data, 16);
    NewCode();
    nlc::PairChallenge c{};
    std::memcpy(c.nonce, hs_nonce_, 16);
    c.tries = uint32_t(tries_);
    return SendLocked(nlc::kPairChallenge, &c, sizeof c);
  }
  if (type == nlc::kPairConfirm && n >= sizeof(nlc::PairConfirm)) {
    if (code_.empty()) return true;
    nlc::PairConfirm pc;
    std::memcpy(&pc, data, sizeof pc);
    const uint8_t* code = reinterpret_cast<const uint8_t*>(code_.data());
    uint8_t mac[32];
    nla::Proof(code, code_.size(), "pair-pc", pc_id_.data(), headset_id_.data(), pc_nonce_, hs_nonce_, mac);
    nlc::PairResult r{};
    if (nla::Equal(mac, pc.mac, 32)) {
      uint8_t mask[32];
      nla::Proof(code, code_.size(), "pair-mask", pc_id_.data(), headset_id_.data(), pc_nonce_, hs_nonce_, mask);
      for (int i = 0; i < 32; i++) key[size_t(i)] = pc.masked_key[i] ^ mask[i];
      SharedPairing().Store(pc_id_, key, connected_name_);
      r.result = nlc::kPaired;
      nla::Proof(key.data(), 32, "pair-hs", pc_id_.data(), headset_id_.data(), pc_nonce_, hs_nonce_, r.mac);
      if (!SendLocked(nlc::kPairResult, &r, sizeof r)) return false;
      Authorized();
      return true;
    }
    if (--tries_ > 0) {
      wrong_ = true;
      r.result = nlc::kWrongCode;
      r.tries = uint32_t(tries_);
      LOGI("control: wrong pairing code typed on %s", connected_name_.c_str());
      return SendLocked(nlc::kPairResult, &r, sizeof r);
    }
    NewCode();   // three wrong codes: another one
    wrong_ = true;
    r.result = nlc::kNewCode;
    if (!SendLocked(nlc::kPairResult, &r, sizeof r)) return false;
    nlc::PairChallenge c{};
    std::memcpy(c.nonce, hs_nonce_, 16);
    c.tries = uint32_t(tries_);
    return SendLocked(nlc::kPairChallenge, &c, sizeof c);
  }
  return true;   // too short or not for this side: ignored
}
