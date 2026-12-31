#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include "newlink_link.h"

#include <winsock2.h>
#include <ws2tcpip.h>

#include "nl_auth.h"
#include "tcp_info.h"

#include <chrono>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <random>
#include <sstream>
#include <vector>

namespace newlink {
namespace {
constexpr uintptr_t kNone = ~uintptr_t(0);

bool RecvAll(SOCKET s, void* buf, size_t n) {
  char* p = static_cast<char*>(buf);
  while (n) {
    int r = recv(s, p, int(n > (1 << 20) ? (1 << 20) : n), 0);
    if (r <= 0) return false;
    p += r;
    n -= size_t(r);
  }
  return true;
}

bool SendAll(SOCKET s, const void* buf, size_t n) {
  const char* p = static_cast<const char*>(buf);
  while (n) {
    int r = send(s, p, int(n > (1 << 20) ? (1 << 20) : n), 0);
    if (r <= 0) return false;
    p += r;
    n -= size_t(r);
  }
  return true;
}

// A message's header and body in one call (WSASend with two buffers): with TCP_NODELAY, two send() calls put the
// few header bytes in a packet of their own, one more packet per message on the Wi-Fi (two per frame for video).
bool SendAll2(SOCKET s, const void* head, size_t head_n, const void* body, size_t body_n) {
  WSABUF b[2];
  b[0].buf = static_cast<char*>(const_cast<void*>(head));
  b[0].len = ULONG(head_n);
  b[1].buf = static_cast<char*>(const_cast<void*>(body));
  b[1].len = ULONG(body_n);
  DWORD sent = 0;
  if (WSASend(s, b, body_n ? 2 : 1, &sent, 0, nullptr, nullptr) != 0) return false;
  // A blocking socket takes everything; finish by hand if it ever does not.
  if (sent < head_n) return SendAll(s, static_cast<const char*>(head) + sent, head_n - sent) && (!body_n || SendAll(s, body, body_n));
  sent -= DWORD(head_n);
  return sent >= body_n || SendAll(s, static_cast<const char*>(body) + sent, body_n - sent);
}

bool SendMessage(SOCKET s, uint8_t type, const void* data, uint32_t size) {
  uint8_t head[5];
  head[0] = type;
  std::memcpy(head + 1, &size, 4);
  return SendAll2(s, head, 5, data, size);
}

int64_t NowUs() {
  return std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

bool Readable(SOCKET s, int ms) {
  fd_set r;
  FD_ZERO(&r);
  FD_SET(s, &r);
  timeval tv{0, ms * 1000};
  return select(0, &r, nullptr, nullptr, &tv) == 1;
}

bool Hex(const std::string& s, uint8_t* out, size_t n) {
  if (s.size() != 2 * n) return false;
  for (size_t i = 0; i < n; i++) {
    int v = 0;
    for (int j = 0; j < 2; j++) {
      char c = s[2 * i + j];
      int d = c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
      if (d < 0) return false;
      v = v * 16 + d;
    }
    out[i] = uint8_t(v);
  }
  return true;
}

std::string HexOf(const uint8_t* p, size_t n) {
  static const char* d = "0123456789abcdef";
  std::string s;
  for (size_t i = 0; i < n; i++) { s += d[p[i] >> 4]; s += d[p[i] & 15]; }
  return s;
}

void Random(uint8_t* p, size_t n) {
  std::random_device rd;   // MSVC: the system's cryptographic generator
  for (size_t i = 0; i < n; i += 4) {
    uint32_t v = rd();
    std::memcpy(p + i, &v, n - i < 4 ? n - i : 4);
  }
}
}  // namespace

const NewLinkLink::Paired* NewLinkLink::Pairing::Find(const uint8_t id[16]) const {
  for (auto& h : headsets)
    if (std::memcmp(h.id, id, 16) == 0) return &h;
  return nullptr;
}

// Lines: "pc <id>", then "headset <id> <key> <date> <name>" per paired headset (hex ids and keys); "#" starts a comment.
NewLinkLink::Pairing NewLinkLink::LoadPairing(const std::string& path) {
  Pairing p;
  std::string file = path;
  if (file.empty()) {
    const char* appdata = std::getenv("APPDATA");
    if (!appdata) return p;
    file = std::string(appdata) + "\\NewLink\\pairing.txt";
  }
  std::ifstream in(file);
  std::string line;
  bool have_pc = false;
  while (std::getline(in, line)) {
    if (!line.empty() && line.back() == '\r') line.pop_back();
    std::istringstream ls(line);
    std::string kind, id, key, since;
    ls >> kind >> id;
    if (kind == "pc") have_pc = Hex(id, p.pc_id, 16);
    if (kind != "headset") continue;
    Paired h;
    ls >> key >> since;   // pairing date (ISO 8601), for the PC app
    if (!Hex(id, h.id, 16) || !Hex(key, h.key, 32)) continue;
    std::getline(ls, h.name);
    while (!h.name.empty() && h.name.front() == ' ') h.name.erase(0, 1);
    p.headsets.push_back(h);
  }
  p.loaded = have_pc;
  return p;
}

bool NewLinkLink::Start() {
  WSADATA w;
  if (WSAStartup(MAKEWORD(2, 2), &w) != 0) return false;
  running_ = true;
  thread_ = std::thread(&NewLinkLink::Loop, this);
  return true;
}

void NewLinkLink::Stop() {
  running_ = false;
  uintptr_t s = sock_.exchange(kNone);
  if (s != kNone) { shutdown(SOCKET(s), SD_BOTH); closesocket(SOCKET(s)); }
  {
    std::lock_guard<std::mutex> l(send_mu_);
    if (joining_ != kNone) shutdown(SOCKET(joining_), SD_BOTH);   // the pairing check ends at once; Loop closes it
  }
  if (thread_.joinable()) thread_.join();
}

// Connects with a time limit (a plain connect to a headset that went to sleep or changed address waits about 20 s).
static bool ConnectWithin(SOCKET s, const sockaddr_in& a, int ms) {
  u_long nb = 1;
  ioctlsocket(s, FIONBIO, &nb);
  bool ok = connect(s, reinterpret_cast<const sockaddr*>(&a), sizeof a) == 0;
  if (!ok && WSAGetLastError() == WSAEWOULDBLOCK) {
    fd_set w, e;
    FD_ZERO(&w);
    FD_ZERO(&e);
    FD_SET(s, &w);
    FD_SET(s, &e);
    timeval tv{ms / 1000, (ms % 1000) * 1000};
    ok = select(0, nullptr, &w, &e, &tv) == 1 && FD_ISSET(s, &w);
  }
  nb = 0;
  ioctlsocket(s, FIONBIO, &nb);
  return ok;
}

// Listens for the headsets' announcements for up to `ms`. It needs Windows Firewall to let UDP in to the program
// (vrserver.exe for the driver), which a PC that never allowed it, or a network marked Public, does not: the PC app
// therefore hands the headset's address over (on_host) and discovery is only the fallback.
bool NewLinkLink::Discover(std::string* host, uint16_t* port, int ms) {
  SOCKET u = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
  BOOL yes = TRUE;
  setsockopt(u, SOL_SOCKET, SO_REUSEADDR, reinterpret_cast<const char*>(&yes), sizeof yes);
  sockaddr_in a{};
  a.sin_family = AF_INET;
  a.sin_port = htons(nlp::kDiscoveryPort);
  a.sin_addr.s_addr = INADDR_ANY;
  if (bind(u, reinterpret_cast<sockaddr*>(&a), sizeof a) != 0) {
    if (TellOnce("bind")) Log("cannot listen for headsets on UDP " + std::to_string(nlp::kDiscoveryPort) + " (port in use)");
    closesocket(u);
    for (int i = 0; i < ms / 100 && running_; i++) std::this_thread::sleep_for(std::chrono::milliseconds(100));
    return false;
  }
  DWORD tmo = 500;
  setsockopt(u, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&tmo), sizeof tmo);
  if (TellOnce("listening")) Log("looking for the headset (UDP " + std::to_string(nlp::kDiscoveryPort) + ")");
  bool found = false;
  const auto until = std::chrono::steady_clock::now() + std::chrono::milliseconds(ms);
  while (running_ && !found && std::chrono::steady_clock::now() < until) {
    nlp::Announce an;
    sockaddr_in from{};
    int fl = sizeof from;
    int r = recvfrom(u, reinterpret_cast<char*>(&an), sizeof an, 0, reinterpret_cast<sockaddr*>(&from), &fl);
    if (r >= 8 && an.magic == nlp::kMagic) {
      char ip[32];
      inet_ntop(AF_INET, &from.sin_addr, ip, sizeof ip);
      if (an.version != nlp::kVersion || r != int(sizeof an)) {
        if (TellOnce(std::string("version ") + ip))
          Log("the headset app at " + std::string(ip) + " speaks protocol version " + std::to_string(an.version) +
              ", this PC " + std::to_string(nlp::kVersion) + ": update both");
        continue;
      }
      an.name[sizeof an.name - 1] = 0;
      // Only headsets paired with this PC. The file is read again for each announcement: a headset paired while
      // SteamVR runs is found at once.
      if (!LoadPairing().Find(an.headset_id)) {
        if (TellOnce(HexOf(an.headset_id, 16)))
          Log(std::string(an.name) + " at " + ip + " is not paired with this PC: pair it in the NewLink app");
        continue;
      }
      *host = ip;
      *port = an.tcp_port;
      Log(std::string("found ") + an.name + " at " + ip);
      found = true;
    }
  }
  closesocket(u);
  return found;
}

void NewLinkLink::Loop() {
  std::vector<uint8_t> buf;
  const auto started = std::chrono::steady_clock::now();
  while (running_) {
    // Where the headset is: the fixed address, else the one the PC app knows (its control channel, no firewall rule
    // needed since the PC connects out), else its announcements on the LAN.
    std::string host = host_;
    uint16_t port = port_;
    if (host.empty() && host_fn_) host = host_fn_();
    if (host.empty()) {
      if (!Discover(&host, &port, 2000)) {
        if (running_ && std::chrono::steady_clock::now() - started > std::chrono::seconds(30) && TellOnce("no announcement"))
          Log("no headset found yet: start the NewLink app on the PC and connect the headset to it (announcements on UDP " +
              std::to_string(nlp::kDiscoveryPort) + " may be blocked by Windows Firewall, e.g. on a network marked Public)");
        continue;
      }
    }
    // The headset app's stream port; headset apps older than the port change listen on the legacy one.
    const uint16_t ports[2] = {port ? port : nlp::kTcpPort, nlp::kLegacyTcpPort};
    SOCKET s = INVALID_SOCKET;
    for (int k = 0; k < 2 && s == INVALID_SOCKET && running_; k++) {
      if (k == 1 && (port || ports[0] == ports[1])) break;   // an announced or fixed port is the only one
      SOCKET c = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
      sockaddr_in a{};
      a.sin_family = AF_INET;
      a.sin_port = htons(ports[k]);
      inet_pton(AF_INET, host.c_str(), &a.sin_addr);
      if (ConnectWithin(c, a, 2000)) {
        s = c;
        port = ports[k];
      } else {
        closesocket(c);
      }
    }
    if (s == INVALID_SOCKET) {
      if (TellOnce("cannot " + host)) Log("cannot connect to " + host + " (is the NewLink app open on the headset?)");
      for (int i = 0; i < 20 && running_; i++) std::this_thread::sleep_for(std::chrono::milliseconds(100));
      continue;
    }
    BOOL nd = TRUE;
    setsockopt(s, IPPROTO_TCP, TCP_NODELAY, reinterpret_cast<const char*>(&nd), sizeof nd);
    int sndbuf = 4 << 20;
    setsockopt(s, SOL_SOCKET, SO_SNDBUF, reinterpret_cast<const char*>(&sndbuf), sizeof sndbuf);
    // A headset that vanished without closing (Wi-Fi lost, asleep): a send that makes no progress for 3 s ends the
    // connection instead of holding the send lock, which SteamVR's own threads take too (haptics).
    DWORD send_tmo = 3000;
    setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, reinterpret_cast<const char*>(&send_tmo), sizeof send_tmo);
    { std::lock_guard<std::mutex> l(send_mu_); joining_ = uintptr_t(s); }
    const bool paired = running_ && Authenticate(uintptr_t(s), LoadPairing());
    { std::lock_guard<std::mutex> l(send_mu_); joining_ = kNone; }
    if (!paired) {
      closesocket(s);
      for (int i = 0; i < 30 && running_; i++) std::this_thread::sleep_for(std::chrono::milliseconds(100));
      continue;
    }
    connected_host_ = host;
    configs_ = 0;
    {
      std::lock_guard<std::mutex> l(send_mu_);
      written_ = 0;
      sock_ = uintptr_t(s);
    }
    Log("connected to " + host);
    StartUdp(host, port);
    if (on_conn_) on_conn_(true);
    while (running_) {   // Stop may have run just before sock_ was set
      uint8_t head[5];
      if (!RecvAll(s, head, 5)) break;
      uint32_t n;
      std::memcpy(&n, head + 1, 4);
      if (n > nlp::kMaxPayload) break;
      buf.resize(n);
      if (n && !RecvAll(s, buf.data(), n)) break;
      if (handler_) handler_(head[0], buf.data(), n);
    }
    {
      std::lock_guard<std::mutex> l(send_mu_);
      if (sock_.exchange(kNone) != kNone) closesocket(s);
    }
    StopUdp();
    Log("disconnected");
    if (on_conn_) on_conn_(false);
    for (int i = 0; i < 10 && running_; i++) std::this_thread::sleep_for(std::chrono::milliseconds(100));
  }
}

bool NewLinkLink::TellOnce(const std::string& tag) {
  for (auto& t : told_)
    if (t == tag) return false;
  told_.push_back(tag);
  return true;
}

// nl_protocol.h kAuthPc / kAuthHeadset / kAuthConfirm. The socket waits at most 5 s for the headset's answer.
bool NewLinkLink::Authenticate(uintptr_t sock, const Pairing& pairing) {
  SOCKET s = SOCKET(sock);
  if (!pairing.loaded) {
    if (TellOnce("no file")) Log("no headset is paired with this PC yet: pair it in the NewLink app");
    return false;
  }
  nlp::AuthPc ap{};
  std::memcpy(ap.pc_id, pairing.pc_id, 16);
  Random(ap.nonce, 16);
  DWORD tmo = 5000;
  setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&tmo), sizeof tmo);
  uint8_t head[5];
  if (!SendMessage(s, nlp::kAuthPc, &ap, sizeof ap) || !RecvAll(s, head, 5)) {
    Log("the headset did not answer the pairing check (headset app too old?)");
    return false;
  }
  uint32_t n = 0;
  std::memcpy(&n, head + 1, 4);
  nlp::AuthHeadset ah{};
  if (head[0] != nlp::kAuthHeadset || n < sizeof ah || n > 4096) {
    Log("unexpected answer to the pairing check");
    return false;
  }
  std::vector<uint8_t> b(n);
  if (!RecvAll(s, b.data(), n)) return false;
  std::memcpy(&ah, b.data(), sizeof ah);
  if (ah.result == nlp::kAuthUnknownPc) {
    Log("the headset does not know this PC any more: pair it again in the NewLink app");
    return false;
  }
  const Paired* h = pairing.Find(ah.headset_id);
  uint8_t mac[32];
  if (h) nla::Proof(h->key, 32, "nlp-hs", pairing.pc_id, ah.headset_id, ap.nonce, ah.nonce, mac);
  if (!h || !nla::Equal(mac, ah.mac, 32)) {
    Log("this headset is not paired with this PC: pair it in the NewLink app");
    return false;
  }
  nlp::AuthConfirm ac{};
  nla::Proof(h->key, 32, "nlp-pc", pairing.pc_id, ah.headset_id, ap.nonce, ah.nonce, ac.mac);
  uint8_t token[32];
  nla::Proof(h->key, 32, "nlp-udp", pairing.pc_id, ah.headset_id, ap.nonce, ah.nonce, token);
  std::memcpy(&udp_token_, token, sizeof udp_token_);
  if (!SendMessage(s, nlp::kAuthConfirm, &ac, sizeof ac)) return false;
  tmo = 0;
  setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&tmo), sizeof tmo);
  Log("paired headset " + h->name + " checked");
  return true;
}

bool NewLinkLink::Send(uint8_t type, const void* data, size_t size) {
  std::lock_guard<std::mutex> l(send_mu_);
  uintptr_t s = sock_;
  if (s == kNone) return false;
  uint8_t head[5];
  head[0] = type;
  uint32_t n = uint32_t(size);
  std::memcpy(head + 1, &n, 4);
  if (type == nlp::kStreamConfig) configs_++;   // the pictures sent from now on wait for it (udp_video.h)
  if (SendAll2(SOCKET(s), head, 5, data, size)) { written_ += 5 + size; return true; }
  shutdown(SOCKET(s), SD_BOTH);
  return false;
}

TcpSample NewLinkLink::SampleQueue() {
  std::lock_guard<std::mutex> l(send_mu_);
  if (sock_ == kNone) return {};
  TcpSample q;
  {
    std::lock_guard<std::mutex> u(udp_mu_);
    if (udp_)
      q = {true, int64_t(udp_->unacked()), udp_->written(), uint32_t(udp_->rtt_us()), uint32_t(udp_->min_rtt_us()),
           udp_->oldest_us(NowUs()) > nlu::kStalledUs};
  }
  if (!q.ok) q = SampleTcp(sock_, written_);
  if (q.ok && path_changed_.exchange(false)) q.written = 0;   // counted afresh: the callers start again, as on a new connection
  return q;
}

// The PC speaks first there, so its firewall lets the headset's answers in.
void NewLinkLink::StartUdp(const std::string& host, uint16_t port) {
  SOCKET u = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
  if (u == INVALID_SOCKET) return;
  int buf = 4 << 20;
  setsockopt(u, SOL_SOCKET, SO_SNDBUF, reinterpret_cast<const char*>(&buf), sizeof buf);
  sockaddr_in a{};
  a.sin_family = AF_INET;
  a.sin_port = htons(port);
  inet_pton(AF_INET, host.c_str(), &a.sin_addr);
  if (connect(u, reinterpret_cast<sockaddr*>(&a), sizeof a) != 0) { closesocket(u); return; }
  udp_sock_ = uintptr_t(u);
  udp_thread_ = std::thread(&NewLinkLink::UdpLoop, this);
}

void NewLinkLink::StopUdp() {
  const uintptr_t u = udp_sock_.exchange(kNone);
  if (udp_thread_.joinable()) udp_thread_.join();
  if (u != kNone) closesocket(SOCKET(u));
}

// Whether the headset takes the video over UDP: an older headset app, or a way that does not carry large datagrams,
// does not answer.
bool NewLinkLink::SayHello(uint32_t run) {
  const SOCKET u = SOCKET(udp_sock_.load());
  std::vector<uint8_t> hello(nlu::kLargest);
  const nlu::Head h{udp_token_ + run, nlu::kHello, 0, 0, run, 0};
  std::memcpy(hello.data(), &h, sizeof h);
  for (int i = 0; i < 6 && udp_sock_ != kNone; i++) {
    send(u, reinterpret_cast<const char*>(hello.data()), int(hello.size()), 0);
    nlu::Head r{};
    if (Readable(u, 50) && recv(u, reinterpret_cast<char*>(&r), sizeof r, 0) == int(sizeof r) && r.token == h.token &&
        r.kind == nlu::kHello)
      return true;
  }
  return false;
}

// Changes over between two pictures. To UDP, the message tells the headset where the pictures sent over TCP end. Back to
// TCP, false when some are still on their way over UDP, unless they are taken for lost.
bool NewLinkLink::SwitchVideo(bool udp, uint32_t run, bool lost) {
  std::lock_guard<std::mutex> l(send_mu_);
  std::lock_guard<std::mutex> u(udp_mu_);
  if (!udp && !lost && udp_ && udp_->unacked()) return false;
  const uint8_t path = udp ? 1 : 0;
  if ((udp || lost) && sock_ != kNone) {
    configs_++;
    if (SendMessage(SOCKET(sock_.load()), nlp::kVideoPath, &path, 1)) written_ += 6;
  }
  if (udp_) Log("video over UDP: " + std::to_string(udp_->pictures()) + " pictures, " + std::to_string(udp_->resent()) + " packets sent again");
  udp_ = udp ? std::make_unique<nlu::Sender>(udp_token_ + run) : nullptr;
  path_changed_ = true;
  return true;
}

// Follows set_udp_video, and takes the headset's answers: what it has, and what to send again.
void NewLinkLink::UdpLoop() {
  SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_HIGHEST);
  const SOCKET u = SOCKET(udp_sock_.load());
  const auto out = [u](const uint8_t* d, size_t n) { send(u, reinterpret_cast<const char*>(d), int(n), 0); };
  uint8_t d[2048];
  uint32_t run = 0;
  bool on = false, refused = false;   // refused: not tried again before the setting changes, or the next connection
  int64_t off_since = 0;
  while (udp_sock_ != kNone) {
    if (!udp_wanted_) refused = false;
    if (!on) {
      if (!udp_wanted_ || refused) {
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
        continue;
      }
      on = SayHello(++run);
      refused = !on;
      if (on) SwitchVideo(true, run, false);
      Log(on ? "video over UDP" : "the headset does not answer on UDP: video over TCP");
      continue;
    }
    // An error (a port that answers no more) is a loss like another: the check below ends it.
    const int n = Readable(u, 10) ? recv(u, reinterpret_cast<char*>(d), sizeof d, 0) : 0;
    const int64_t now = NowUs();
    bool dead, settled;
    {
      std::lock_guard<std::mutex> l(udp_mu_);
      nlu::Head h;
      if (n >= int(sizeof h)) {
        std::memcpy(&h, d, sizeof h);
        if (h.token == udp_token_ + run) udp_->OnMessage(h, d + sizeof h, size_t(n) - sizeof h, now, out);
      }
      udp_->Poll(now, out);
      dead = udp_->oldest_us(now) > 3000000;
      settled = udp_->unacked() == 0;
    }
    if (dead) {
      Log("no answer on UDP for 3 s: video over TCP");
      SwitchVideo(false, run, true);
      on = false;
      refused = true;
    } else if (udp_wanted_) {
      off_since = 0;
    } else {
      // Back to TCP once the headset has every picture; one sent meanwhile over UDP would come after those over TCP.
      if (!off_since) off_since = now;
      const bool late = now - off_since > 500000;
      if ((settled || late) && SwitchVideo(false, run, late)) {
        on = false;
        off_since = 0;
        Log("video over TCP");
      }
    }
  }
  if (on) SwitchVideo(false, run, true);
}

bool NewLinkLink::SendVideo(const nlp::VideoHeader& h, const uint8_t* data, size_t size) {
  std::unique_lock<std::mutex> l(send_mu_);
  uintptr_t s = sock_;
  if (s == kNone) return false;
  {
    std::lock_guard<std::mutex> v(udp_mu_);
    const uintptr_t u = udp_sock_;
    if (udp_ && u != kNone) {
      l.unlock();   // the messages over TCP need not wait for the picture
      udp_->Send(&h, sizeof h, data, size, configs_, NowUs(),
                 [u](const uint8_t* d, size_t n) { send(SOCKET(u), reinterpret_cast<const char*>(d), int(n), 0); });
      return true;
    }
  }
  uint8_t head[5 + sizeof h];
  head[0] = nlp::kVideo;
  uint32_t n = uint32_t(sizeof h + size);
  std::memcpy(head + 1, &n, 4);
  std::memcpy(head + 5, &h, sizeof h);
  if (SendAll2(SOCKET(s), head, sizeof head, data, size)) { written_ += sizeof head + size; return true; }
  shutdown(SOCKET(s), SD_BOTH);
  return false;
}

}  // namespace newlink
