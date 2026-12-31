#include "net.h"
#include "links.h"
#include "pairing.h"
#include "priority.h"
#include "shared.h"
#include "../../src/nl_auth.h"

#include <android/log.h>
#include <arpa/inet.h>
#include <poll.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <sys/socket.h>
#include <unistd.h>

#include <cerrno>
#include <chrono>
#include <cstring>

#define LOGI(...) __android_log_print(ANDROID_LOG_INFO, "NewLink", __VA_ARGS__)

static bool RecvAll(int s, void* buf, size_t n) {
  uint8_t* p = static_cast<uint8_t*>(buf);
  while (n) {
    ssize_t r = recv(s, p, n, 0);
    if (r <= 0) return false;
    p += r;
    n -= size_t(r);
  }
  return true;
}

static bool SendRaw(int s, uint8_t type, const void* data, uint32_t size) {
  uint8_t m[5 + 128];
  if (size > 128) return false;
  m[0] = type;
  std::memcpy(m + 1, &size, 4);
  std::memcpy(m + 5, data, size);
  return send(s, m, 5 + size, MSG_NOSIGNAL) == ssize_t(5 + size);
}

void Net::Start(const std::string& device_name, Handler on_message, std::function<void(bool)> on_connection) {
  name_ = device_name;
  on_message_ = std::move(on_message);
  on_connection_ = std::move(on_connection);
  run_ = true;
  announce_thread_ = std::thread(&Net::AnnounceLoop, this);
  serve_thread_ = std::thread(&Net::ServeLoop, this);
}

void Net::Stop() {
  run_ = false;
  int l = listen_.exchange(-1), c = client_.exchange(-1);
  if (l >= 0) { shutdown(l, SHUT_RDWR); close(l); }
  if (c >= 0) {
    shutdown(c, SHUT_RDWR);
    std::lock_guard<std::mutex> g(send_mu_);   // a Send still writing to it ends first (its number may be reused)
    close(c);
  }
  {
    std::lock_guard<std::mutex> g(send_mu_);
    if (joining_ >= 0) shutdown(joining_, SHUT_RDWR);   // the pairing check ends at once; ServeLoop closes it
  }
  if (announce_thread_.joinable()) announce_thread_.join();
  if (serve_thread_.joinable()) serve_thread_.join();
}

void Net::AnnounceLoop() {
  int s = socket(AF_INET, SOCK_DGRAM, 0);
  int one = 1;
  setsockopt(s, SOL_SOCKET, SO_BROADCAST, &one, sizeof one);
  sockaddr_in to{};
  to.sin_family = AF_INET;
  to.sin_port = htons(nlp::kDiscoveryPort);
  to.sin_addr.s_addr = INADDR_BROADCAST;
  nlp::Announce a{};
  a.magic = nlp::kMagic;
  a.version = nlp::kVersion;
  a.tcp_port = nlp::kTcpPort;
  std::strncpy(a.name, name_.c_str(), sizeof a.name - 1);
  const Pairing::Id id = SharedPairing().headset_id();
  std::memcpy(a.headset_id, id.data(), 16);
  while (run_) {
    if (client_ < 0) sendto(s, &a, sizeof a, 0, reinterpret_cast<sockaddr*>(&to), sizeof to);
    for (int i = 0; i < 10 && run_; i++) std::this_thread::sleep_for(std::chrono::milliseconds(100));
  }
  close(s);
}

static int64_t NowUs() {
  return std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

// The video's socket (udp_video.h); -1: the PC gets no answer there and sends the video over TCP.
static int OpenUdp() {
  int u = socket(AF_INET, SOCK_DGRAM, 0);
  if (u < 0) return -1;
  int rcv = 4 << 20;
  setsockopt(u, SOL_SOCKET, SO_RCVBUF, &rcv, sizeof rcv);
  sockaddr_in a{};
  a.sin_family = AF_INET;
  a.sin_port = htons(nlp::kTcpPort);
  a.sin_addr.s_addr = INADDR_ANY;
  if (bind(u, reinterpret_cast<sockaddr*>(&a), sizeof a) != 0) {
    LOGI("cannot listen on UDP %d", nlp::kTcpPort);
    close(u);
    return -1;
  }
  return u;
}

// Takes what came and hands the whole pictures over.
void Net::ReadUdp(int u, nlu::Receiver& video, uint8_t configs) {
  constexpr int kBatch = 16;
  udp_buf_.resize(kBatch * nlu::kLargest);
  const auto out = [u](const uint8_t* d, size_t n) { send(u, d, n, MSG_DONTWAIT | MSG_NOSIGNAL); };
  for (int round = 0; round < 8; round++) {   // then the TCP messages get their turn
    mmsghdr m[kBatch] = {};
    iovec v[kBatch];
    sockaddr_in from[kBatch];
    for (int i = 0; i < kBatch; i++) {
      v[i] = {udp_buf_.data() + i * nlu::kLargest, nlu::kLargest};
      m[i].msg_hdr.msg_iov = &v[i];
      m[i].msg_hdr.msg_iovlen = 1;
      m[i].msg_hdr.msg_name = &from[i];
      m[i].msg_hdr.msg_namelen = sizeof from[i];
    }
    const int n = recvmmsg(u, m, kBatch, MSG_DONTWAIT, nullptr);
    for (int i = 0; i < n; i++) {
      const uint8_t* d = static_cast<const uint8_t*>(v[i].iov_base);
      const bool started = video.started();
      video.OnDatagram(d, m[i].msg_len, NowUs(), [&](const uint8_t* r, size_t size) {
        // Connected, the kernel finds the socket early and only takes this PC's datagrams.
        if (!started) connect(u, reinterpret_cast<sockaddr*>(&from[i]), sizeof from[i]);
        out(r, size);
      });
      if (!started && video.started()) LOGI("the PC can send the video over UDP");
      bytes_received += m[i].msg_len;
    }
    video.Poll(configs, n < kBatch, NowUs(), out, [this](const uint8_t* d, size_t size) { on_message_(nlp::kVideo, d, size); });
    if (n < kBatch) break;
  }
}

// Until it comes, at most every 200 ms.
void Net::AskKeyFrame(const nlu::Receiver& video) {
  const int64_t now = NowUs();
  if (now - key_asked_us_ < 200000) return;
  key_asked_us_ = now;
  LOGI("video over UDP: %u pictures given up, key frame asked", video.given_up());
  Send(nlp::kKeyFrameRequest, nullptr, 0);
}

void Net::ServeLoop() {
  RaiseThreadPriority("network");
  int l = socket(AF_INET, SOCK_STREAM, 0);
  int one = 1;
  setsockopt(l, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
  sockaddr_in addr{};
  addr.sin_family = AF_INET;
  addr.sin_port = htons(nlp::kTcpPort);
  addr.sin_addr.s_addr = INADDR_ANY;
  if (bind(l, reinterpret_cast<sockaddr*>(&addr), sizeof addr) != 0 || listen(l, 1) != 0) {
    LOGI("cannot listen on TCP %d", nlp::kTcpPort);
    close(l);
    return;
  }
  listen_ = l;
  std::vector<uint8_t> buf;
  while (run_) {
    sockaddr_in peer{};
    socklen_t len = sizeof peer;
    int c = accept(l, reinterpret_cast<sockaddr*>(&peer), &len);
    if (c < 0) continue;
    setsockopt(c, IPPROTO_TCP, TCP_NODELAY, &one, sizeof one);
    int rcv = 4 << 20;
    setsockopt(c, SOL_SOCKET, SO_RCVBUF, &rcv, sizeof rcv);
    timeval tv{0, 200000};  // a stalled PC must not block the render thread for long
    setsockopt(c, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof tv);
    char ip[32];
    inet_ntop(AF_INET, &peer.sin_addr, ip, sizeof ip);
    // Open before the pairing check ends: the PC says hello there right after it.
    const int u = OpenUdp();
    { std::lock_guard<std::mutex> g(send_mu_); joining_ = c; }
    const bool paired = run_ && Authenticate(c, ip);
    { std::lock_guard<std::mutex> g(send_mu_); joining_ = -1; }
    if (!paired) {
      close(c);
      if (u >= 0) close(u);
      continue;
    }
    LOGI("PC connected from %s", ip);
    client_ = c;
    if (on_connection_) on_connection_(true);
    uint32_t removals = SharedPairing().removals();
    const int link = links::LinkOf(peer.sin_addr);
    nlu::Receiver video(udp_token_);
    uint8_t configs = 0;   // StreamConfig and kVideoPath messages received
    while (run_) {   // Stop may have run just before client_ was set
      if (SharedPairing().removals() != removals) {   // a key went (control.cpp): still this PC's?
        removals = SharedPairing().removals();
        if (!SharedPairing().Find(pc_, nullptr)) {
          LOGI("stream: the PC forgot this headset, stream closed");
          break;
        }
      }
      if (const int now = SharedControl().driver_link(); now && now != link) {   // the driver comes back on the new way
        LOGI("stream: the PC is now reached another way (%d, was %d), stream moved", now, link);
        break;
      }
      pollfd p[2] = {{c, POLLIN, 0}, {u, POLLIN, 0}};   // poll leaves out a negative u
      if (poll(p, 2, video.busy() || video.wants_key() ? 2 : 100) < 0 && errno != EINTR) break;
      // One thread for both, so that the messages still come one at a time.
      if (u >= 0) {
        ReadUdp(u, video, configs);
        if (video.wants_key()) AskKeyFrame(video);
      }
      if (!p[0].revents) continue;
      uint8_t head[5];
      if (!RecvAll(c, head, 5)) break;
      uint32_t n;
      std::memcpy(&n, head + 1, 4);
      if (n > nlp::kMaxPayload) break;
      buf.resize(n);
      const auto from = std::chrono::steady_clock::now();
      if (n && !RecvAll(c, buf.data(), n)) break;
      receive_ns = std::chrono::nanoseconds(std::chrono::steady_clock::now() - from).count();
      bytes_received += n + 5;
      if (head[0] == nlp::kVideo && !video.ShowTcp(buf.data(), n, NowUs())) continue;
      if (head[0] == nlp::kStreamConfig || head[0] == nlp::kVideoPath) configs++;
      if (head[0] == nlp::kVideoPath) {
        const bool udp = n && buf[0];
        if (!udp) video.Abandon(NowUs());
        LOGI("video over %s", udp ? "UDP" : "TCP, UDP does not get through any more");
        continue;
      }
      on_message_(head[0], buf.data(), n);
    }
    LOGI("PC disconnected");
    if (u >= 0) close(u);
    if (video.started()) LOGI("video over UDP: %u requests, %u pictures given up", video.asked(), video.given_up());
    {
      std::lock_guard<std::mutex> g(send_mu_);
      if (client_.exchange(-1) >= 0) close(c);
    }
    if (on_connection_) on_connection_(false);
  }
  if (listen_.exchange(-1) == l) close(l);   // Stop ran before the socket was published: closed here
}

// nl_protocol.h kAuthPc / kAuthHeadset / kAuthConfirm: the PC must know the key this headset shares with it.
bool Net::Authenticate(int c, const char* ip) {
  timeval tv{5, 0};
  setsockopt(c, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
  uint8_t head[5], buf[128];
  uint32_t n = 0;
  auto read = [&](uint8_t want, size_t size) {
    if (!RecvAll(c, head, 5)) return false;
    std::memcpy(&n, head + 1, 4);
    if (head[0] != want || n < size || n > sizeof buf) return false;
    return RecvAll(c, buf, n);
  };
  if (!read(nlp::kAuthPc, sizeof(nlp::AuthPc))) {
    LOGI("stream: %s did not prove it is paired (NewLink on the PC too old?)", ip);
    return false;
  }
  nlp::AuthPc ap;
  std::memcpy(&ap, buf, sizeof ap);
  Pairing::Id pc;
  std::memcpy(pc.data(), ap.pc_id, 16);
  const Pairing::Id hs = SharedPairing().headset_id();
  Pairing::Key key;
  nlp::AuthHeadset ah{};
  std::memcpy(ah.headset_id, hs.data(), 16);
  Pairing::Random(ah.nonce, 16);
  if (!SharedPairing().Find(pc, &key)) {
    ah.result = nlp::kAuthUnknownPc;
    SendRaw(c, nlp::kAuthHeadset, &ah, sizeof ah);
    LOGI("stream: %s is not paired with this headset", ip);
    return false;
  }
  ah.result = nlp::kAuthOk;
  nla::Proof(key.data(), 32, "nlp-hs", ap.pc_id, hs.data(), ap.nonce, ah.nonce, ah.mac);
  if (!SendRaw(c, nlp::kAuthHeadset, &ah, sizeof ah) || !read(nlp::kAuthConfirm, sizeof(nlp::AuthConfirm))) return false;
  uint8_t mac[32];
  nla::Proof(key.data(), 32, "nlp-pc", ap.pc_id, hs.data(), ap.nonce, ah.nonce, mac);
  if (!nla::Equal(mac, buf, 32)) {
    LOGI("stream: %s failed the pairing check", ip);
    return false;
  }
  uint8_t token[32];
  nla::Proof(key.data(), 32, "nlp-udp", ap.pc_id, hs.data(), ap.nonce, ah.nonce, token);
  std::memcpy(&udp_token_, token, sizeof udp_token_);
  tv = timeval{0, 0};
  setsockopt(c, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
  // A PC that vanished without closing (crash, sleep, Wi-Fi lost) is noticed within about 3 s, not never.
  int one = 1, three = 3, user_ms = 3000;
  setsockopt(c, SOL_SOCKET, SO_KEEPALIVE, &one, sizeof one);
  setsockopt(c, IPPROTO_TCP, TCP_KEEPIDLE, &one, sizeof one);
  setsockopt(c, IPPROTO_TCP, TCP_KEEPINTVL, &one, sizeof one);
  setsockopt(c, IPPROTO_TCP, TCP_KEEPCNT, &three, sizeof three);
  setsockopt(c, IPPROTO_TCP, TCP_USER_TIMEOUT, &user_ms, sizeof user_ms);
  pc_ = pc;
  return true;
}

// Messages the next one of their kind replaces, sent all the time: nothing is lost by leaving one out.
static bool Replaceable(uint8_t type) {
  switch (type) {
    case nlp::kTracking: case nlp::kGaze: case nlp::kFace: case nlp::kBody: case nlp::kHands: case nlp::kMicrophone:
    case nlp::kStats: case nlp::kBattery: case nlp::kFingers: return true;
    default: return false;
  }
}

bool Net::Send(uint8_t type, const void* data, size_t size) {
  std::lock_guard<std::mutex> g(send_mu_);
  int c = client_;
  if (c < 0) return false;
  // The network stalls and the send buffer fills up: these wait for nothing, they are left out. Blocking here closed the
  // stream after 200 ms (SO_SNDTIMEO), and held the render thread meanwhile. Linux calls a socket writable while a third
  // of its buffer is free, so there is room for a whole message, and the others (keys, settings) keep that third.
  if (Replaceable(type)) {
    pollfd p{c, POLLOUT, 0};
    if (poll(&p, 1, 0) == 0) return false;
  }
  uint8_t head[5];
  head[0] = type;
  uint32_t n = uint32_t(size);
  std::memcpy(head + 1, &n, 4);
  iovec v[2] = {{head, 5}, {const_cast<void*>(data), size}};
  msghdr m{};
  m.msg_iov = v;
  m.msg_iovlen = 2;
  size_t total = 5 + size, done = 0;
  while (done < total) {
    ssize_t r = sendmsg(c, &m, MSG_NOSIGNAL);
    if (r <= 0) {
      shutdown(c, SHUT_RDWR);  // the receive loop notices and cleans up
      return false;
    }
    done += size_t(r);
    // Advance the iovecs past what was sent (rare: messages are small).
    size_t k = size_t(r);
    while (m.msg_iovlen && k >= m.msg_iov[0].iov_len) { k -= m.msg_iov[0].iov_len; m.msg_iov++; m.msg_iovlen--; }
    if (m.msg_iovlen) { m.msg_iov[0].iov_base = static_cast<uint8_t*>(m.msg_iov[0].iov_base) + k; m.msg_iov[0].iov_len -= k; }
  }
  return true;
}
