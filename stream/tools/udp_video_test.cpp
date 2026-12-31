// udp_video_test: Sender and Receiver (src/udp_video.h) over a simulated link that delays, loses, stalls and lies.
#include <cstdio>
#include <deque>
#include <map>
#include <memory>
#include <random>
#include <vector>

#include "../src/udp_video.h"

using Bytes = std::vector<uint8_t>;
static int failures = 0;
static void Check(bool ok, const char* what) {
  std::printf("%s  %s\n", ok ? "ok  " : "FAIL", what);
  if (!ok) failures++;
}

struct Link {   // first in, first out, 1.5 ms each way
  std::deque<std::pair<int64_t, Bytes>> down, up;
};

struct Result {
  int sent = 0, shown = 0, left_out = 0, wrong = 0, late = 0, keys = 0;
  int64_t worst = 0;
  uint64_t resent = 0;
  uint32_t given_up = 0;
  bool idle = false;
};

// Ten seconds of two eyes at 90 Hz. loss: per packet (a datagram of several is lost with any of them). From stall_from to
// stall_to nothing arrives, late only (drop false) or never (drop true).
static Result Run(double loss, int64_t stall_from = 0, int64_t stall_to = 0, bool drop = false, bool stop_early = false) {
  constexpr uint64_t kToken = 0x1122334455667788;
  auto tx = std::make_unique<nlu::Sender>(kToken);
  nlu::Receiver rx(kToken - 1);   // the sender's token is that of run 1
  const nlu::Head hello{kToken, nlu::kHello, 0, 0, 1, 0};
  rx.OnDatagram(reinterpret_cast<const uint8_t*>(&hello), sizeof hello, 0, [](const uint8_t*, size_t) {});
  Link link;
  std::mt19937 rng(7);
  std::uniform_real_distribution<double> uniform;
  Result r;
  int64_t now = 1000000, free_at = 0;
  const int64_t start = now;
  const auto stalled = [&] { return now - start >= stall_from && now - start < stall_to; };
  const auto down = [&](const uint8_t* d, size_t n) {
    bool lost = drop && stalled();
    for (size_t k = 0; k < (n + 1471) / 1472; k++) lost = lost || uniform(rng) < loss;
    free_at = std::max(free_at, now) + int64_t(n) * 8 / 400;   // 400 Mb/s
    if (!lost) link.down.push_back({free_at + 1500, Bytes(d, d + n)});
  };
  const auto up = [&](const uint8_t* d, size_t n) {
    if (!(drop && stalled()) && uniform(rng) >= loss) link.up.push_back({now + 1500, Bytes(d, d + n)});
  };
  std::map<uint32_t, int64_t> sent_at;
  uint32_t frame = 0, last[2] = {};
  bool key = true;
  int64_t next_frame = now;
  const int64_t end = start + 10000000, tail = end + 500000;
  for (; now < tail; now += 250) {
    if (now >= next_frame && now < end && !(stop_early && now - start > 5000000)) {
      next_frame += 11111;
      if (tx->oldest_us(now) > nlu::kStalledUs) {
        r.left_out++;
      } else {
        frame++;
        sent_at[frame] = now;
        for (uint8_t e = 0; e < 2; e++) {
          nlp::VideoHeader h{};
          h.eye = e;
          h.flags = key;
          h.frame = frame;
          Bytes body(size_t(100000 + rng() % 60000), uint8_t(frame * 2 + e));
          tx->Send(&h, sizeof h, body.data(), body.size(), 0, now, down);
          r.sent++;
        }
        r.keys += key;
        key = false;
      }
    }
    if (drop || !stalled())
      while (!link.down.empty() && link.down.front().first <= now) {
        rx.OnDatagram(link.down.front().second.data(), link.down.front().second.size(), now, up);
        link.down.pop_front();
      }
    rx.Poll(0, true, now, up, [&](const uint8_t* d, size_t n) {
      nlp::VideoHeader h;
      std::memcpy(&h, d, sizeof h);
      const bool is_key = h.flags & 1;
      // Each picture must follow the one it was made from.
      if (!is_key && h.frame != last[h.eye] + 1) r.wrong++;
      last[h.eye] = h.frame;
      for (size_t i = sizeof h; i < n; i++)
        if (d[i] != uint8_t(h.frame * 2 + h.eye)) { r.wrong++; break; }
      r.shown++;
      const int64_t took = now - sent_at[h.frame];
      r.worst = std::max(r.worst, took);
      r.late += took > 25000;
    });
    if (rx.wants_key()) key = true;
    if (drop || !stalled())
      while (!link.up.empty() && link.up.front().first <= now) {
        nlu::Head h;
        Bytes& d = link.up.front().second;
        std::memcpy(&h, d.data(), sizeof h);
        tx->OnMessage(h, d.data() + sizeof h, d.size() - sizeof h, now, down);
        link.up.pop_front();
      }
    tx->Poll(now, down);
  }
  r.resent = tx->resent();
  r.given_up = rx.given_up();
  r.idle = !rx.busy() && tx->unacked() == 0;
  std::printf("      sent %d shown %d left out %d late %d worst %.1f ms resent %llu given up %u key frames %d\n", r.sent, r.shown,
              r.left_out, r.late, r.worst / 1000.0, static_cast<unsigned long long>(r.resent), r.given_up, r.keys);
  return r;
}

int main() {
  Result r = Run(0);
  Check(r.shown == r.sent && !r.wrong && !r.resent && !r.left_out && r.idle, "clean link: everything once, nothing asked again");
  r = Run(0.001);
  Check(r.shown == r.sent && !r.wrong && r.idle && r.worst < 40000, "0.1 % lost: every picture arrives");
  r = Run(0.01);
  Check(r.shown == r.sent && !r.wrong && r.idle && r.worst < 60000, "1 % lost: every picture arrives");
  r = Run(0.05);
  Check(!r.wrong && r.idle && r.shown > r.sent * 9 / 10, "5 % lost: nothing wrong is shown");
  r = Run(0, 2000000, 2150000);
  Check(r.shown == r.sent && !r.wrong && r.idle && r.left_out > 5 && r.worst < 230000 && r.resent < 600,
        "150 ms stall: pictures left out before encoding, little sent twice");
  r = Run(0, 2000000, 2150000, true);
  Check(!r.wrong && r.idle && r.shown > r.sent - 30, "150 ms where everything is lost: recovers");
  r = Run(0, 4990000, 5200000, true, true);
  Check(!r.wrong && r.idle, "the last pictures are lost and none follows: the PC's probe finds out");

  // What does not come from the PC, or is damaged, changes nothing.
  nlu::Receiver rx(4);
  int out = 0, shown = 0;
  const auto count = [&](const uint8_t*, size_t) { out++; };
  const auto show = [&](const uint8_t*, size_t) { shown++; };
  uint8_t d[nlu::kLargest] = {};
  const auto put = [&](nlu::Head h, size_t size) { std::memcpy(d, &h, sizeof h); rx.OnDatagram(d, size, 1000, count); };
  put({6, nlu::kHello, 0, 0, 1, 0}, sizeof d);                             // another token
  put({5, nlu::kData, 0, 0, 1, 100}, sizeof(nlu::Head) + 100);             // before any hello
  rx.Poll(0, true, 1000, count, show);
  Check(!out && !shown && !rx.busy() && !rx.started(), "nothing without the right hello");
  put({5, nlu::kHello, 0, 0, 1, 0}, sizeof d);
  Check(out == 1 && rx.started(), "hello is answered");
  out = 0;
  put({5, nlu::kData, 0, 0, 1, 0}, sizeof d);                              // no size
  put({5, nlu::kData, 0, 0, 1, 0xFFFFFFFF}, sizeof d);                     // too large
  put({5, nlu::kData, 0, 9, 1, 100}, sizeof(nlu::Head) + 100);             // past the end
  put({5, nlu::kData, 0, 0, 1, 5000}, sizeof(nlu::Head) + 100);            // a part of a cell
  put({5, nlu::kData, 0, 0, 0xFFFFFFF0, 100}, sizeof(nlu::Head) + 100);    // a sequence number from nowhere
  put({5, nlu::kData, 0, 0, 1, 100}, 7);                                   // cut short
  rx.Poll(0, true, 1000, count, show);
  Check(!out && !shown && !rx.busy(), "foreign and damaged datagrams are ignored");
  put({5, nlu::kData, 1, 0, 1, 100}, sizeof(nlu::Head) + 100);
  rx.Poll(0, true, 1000, count, show);
  Check(!shown, "a picture waits for the StreamConfig sent before it");
  rx.Poll(1, true, 1000, count, show);
  Check(shown == 1, "and is shown once that came");
  put({6, nlu::kHello, 0, 0, 2, 0}, sizeof d);
  put({5, nlu::kData, 1, 0, 2, 100}, sizeof(nlu::Head) + 100);
  put({5, nlu::kHello, 0, 0, 1, 0}, sizeof d);
  rx.Poll(1, true, 1000, count, show);
  Check(shown == 1, "a new run: the old one's late datagrams are ignored");
  put({6, nlu::kData, 1, 0, 1, 100}, sizeof(nlu::Head) + 100);
  rx.Poll(1, true, 1000, count, show);
  Check(shown == 2, "and its pictures count from 1 again");

  // Picture 2 (left eye) never comes: given up, and the left eye waits for a key frame while asking for it.
  nlu::Receiver lossy(4);
  const nlu::Head hi{5, nlu::kHello, 0, 0, 1, 0};
  lossy.OnDatagram(reinterpret_cast<const uint8_t*>(&hi), sizeof hi, 0, count);
  std::vector<uint32_t> frames;
  const auto list = [&](const uint8_t* p, size_t) { nlp::VideoHeader h; std::memcpy(&h, p, sizeof h); frames.push_back(h.frame); };
  const auto picture = [&](uint32_t seq, uint8_t flags, int64_t at) {
    struct { nlu::Head head; nlp::VideoHeader video; } m{};
    m.head = {5, nlu::kData, 0, 0, seq, sizeof m.video};
    m.video.flags = flags;
    m.video.frame = seq;
    lossy.OnDatagram(reinterpret_cast<uint8_t*>(&m), sizeof m, at, count);
    lossy.Poll(0, true, at, count, list);
  };
  picture(1, 1, 1000);
  picture(3, 0, 2000);
  lossy.Poll(0, true, 50000, count, list);
  Check(frames.size() == 1 && !lossy.wants_key(), "a picture waits for the one before it");
  lossy.Poll(0, true, 70000, count, list);
  Check(frames.size() == 1 && lossy.wants_key() && lossy.given_up() == 1, "given up: nothing made from it is shown");
  picture(4, 1, 80000);
  picture(5, 0, 81000);
  Check(frames.size() == 3 && !lossy.wants_key(), "a key frame starts again");
  lossy.Abandon(90000);
  nlp::VideoHeader tcp{};
  Check(!lossy.ShowTcp(reinterpret_cast<uint8_t*>(&tcp), sizeof tcp, 90000) && lossy.wants_key(), "back on TCP: waits for a key frame");
  tcp.flags = 1;
  Check(lossy.ShowTcp(reinterpret_cast<uint8_t*>(&tcp), sizeof tcp, 91000), "and takes it");

  auto tx = std::make_unique<nlu::Sender>(5);
  size_t sent = 0;
  const auto bytes = [&](const uint8_t*, size_t n) { sent += n; };
  Bytes body(100000);
  tx->Send(d, 40, body.data(), body.size(), 0, 1000000, bytes);
  sent = 0;
  std::vector<nlu::Range> ranges(300, nlu::Range{0, 0xFFFF});
  tx->OnMessage({5, nlu::kAsk, 0, 0, 1, 0}, reinterpret_cast<uint8_t*>(ranges.data()), ranges.size() * sizeof ranges[0], 2000000, bytes);
  Check(sent > 100000 && sent < 110000, "a request cannot ask for more than the picture");
  std::printf("%s\n", failures ? "FAILED" : "all good");
  return failures != 0;
}
