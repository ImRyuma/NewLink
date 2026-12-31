// Video over UDP: the PC cuts each picture (VideoHeader + access unit, one eye) into datagrams, the headset puts them
// back together, asks again for what is missing and hands the pictures over in order. TCP resends too, but slows down
// for seconds when a Wi-Fi stall looks like a loss, and never gives a picture up. Everything but the video stays on TCP.
// Pure logic, the sockets are in newlink_link.cpp and headset/src/net.cpp; checked by tools/udp_video_test.cpp.
//
// The headset listens on UDP nlp::kTcpPort. The PC sends kHello; a headset that answers gets the video this way, any
// other (an older app, a network that drops large datagrams, the Internet link) keeps it on TCP. The PC can change over
// and back while streaming: each hello starts a new run, from picture 1.
// Each datagram starts with a token: one both sides derive from the pairing key and the connection's nonces, plus the run.
#pragma once
#include <algorithm>
#include <cstdint>
#include <cstring>
#include <map>
#include <vector>

#include "nl_protocol.h"

namespace nlu {

enum Kind : uint8_t {
  kHello = 1,   // PC -> headset, as long as the largest datagram: starts run `seq`; answered with the header alone
  kData = 2,    // PC -> headset: cells of picture `seq`, from cell `first`
  kDone = 3,    // headset -> PC: every picture up to `seq` was handed over or given up
  kAsk = 4,     // headset -> PC: Range array, the cells of picture `seq` to send again
};

#pragma pack(push, 1)
struct Head {
  uint64_t token;
  uint8_t kind;
  uint8_t config;   // kData: how many StreamConfig and kVideoPath messages TCP carried before this picture (modulo 256)
  uint16_t first;
  uint32_t seq;     // from 1 on each run
  uint32_t size;    // kData: bytes of the whole picture
};
struct Range { uint16_t first, count; };
#pragma pack(pop)

// A picture is numbered in cells that fit an unfragmented packet. On a clean link a datagram carries several and IP cuts
// it up: the headset's kernel handles UDP packet by packet but only passes whole datagrams up, which made 190 Mb/s
// arrive 1.3 ms sooner on a PICO 4 Pro. One lost packet then loses them all, so single cells while there are losses.
constexpr int kCell = 1440, kCellsPerDatagram = 11;
constexpr size_t kLargest = sizeof(Head) + size_t(kCell) * kCellsPerDatagram;
constexpr uint32_t kWindow = 64;         // pictures kept on both sides
constexpr int64_t kQuietUs = 12000;      // nothing for this long: the end of the picture is missing (3 ms asked for much that was only late)
constexpr int64_t kAskAgainUs = 6000;    // a request goes unanswered: a round trip takes 2 to 4 ms
constexpr int64_t kGiveUpUs = 60000;     // a later picture has been waiting this long: a key frame comes sooner
constexpr int64_t kStalledUs = 40000;    // a picture on its way for this long: the PC leaves new ones out
constexpr int64_t kSmallUs = 2000000;    // single cells for this long after a loss
constexpr int64_t kKeyValveUs = 1000000; // pictures are shown without a key frame after this: an encoder may not obey

inline uint32_t Cells(uint32_t size) { return (size + kCell - 1) / kCell; }

// PC side. Not thread safe. `Out` is called with each datagram.
class Sender {
 public:
  explicit Sender(uint64_t token) : token_(token) {}

  template <typename Out>
  void Send(const void* head, size_t head_size, const uint8_t* data, size_t size, uint8_t config, int64_t now, Out&& out) {
    Picture& p = ring_[++seq_ % kWindow];
    p.seq = seq_;
    p.config = config;
    p.sent = now;
    p.resent = 0;
    p.bytes.resize(head_size + size);
    std::memcpy(p.bytes.data(), head, head_size);
    std::memcpy(p.bytes.data() + head_size, data, size);
    written_ += p.bytes.size();
    p.written = written_;
    const uint32_t step = now < small_until_ ? 1 : kCellsPerDatagram;
    for (uint32_t c = 0, n = Cells(uint32_t(p.bytes.size())); c < n; c += step) Put(p, c, std::min(step, n - c), out);
  }

  // A datagram from the headset, its token already checked.
  template <typename Out>
  void OnMessage(const Head& h, const uint8_t* body, size_t size, int64_t now, Out&& out) {
    if (h.kind == kDone) {
      if (h.seq <= done_ || h.seq > seq_) return;
      const Picture& p = ring_[h.seq % kWindow];
      if (p.seq == h.seq) {
        acked_ = p.written;
        rtt_us_ = now - p.sent;
        min_rtt_us_ = min_rtt_us_ ? std::min(min_rtt_us_, rtt_us_) : rtt_us_;
      }
      done_ = h.seq;
      progress_ = now;
    } else if (h.kind == kAsk) {
      Picture& p = ring_[h.seq % kWindow];
      // The requests of a stall arrive together: one answer serves them all.
      if (!h.seq || p.seq != h.seq || h.seq <= done_ || now - p.resent < 4000) return;
      p.resent = progress_ = now;
      small_until_ = now + kSmallUs;
      const uint32_t cells = Cells(uint32_t(p.bytes.size()));
      uint32_t left = cells;   // ranges that overlap cannot ask for more than the picture
      for (size_t i = 0; i + sizeof(Range) <= size && left; i += sizeof(Range)) {
        Range r;
        std::memcpy(&r, body + i, sizeof r);
        for (uint32_t c = r.first; c < std::min(cells, uint32_t(r.first) + r.count) && left; c++, left--) {
          Put(p, c, 1, out);
          resent_++;
        }
      }
    }
  }

  // Every few ms. When all of a picture was lost the headset does not know of it: its last cell is sent again.
  template <typename Out>
  void Poll(int64_t now, Out&& out) {
    if (done_ == seq_ || now - std::max({progress_, probed_, ring_[seq_ % kWindow].sent}) < 30000) return;
    probed_ = now;
    Picture& p = ring_[seq_ % kWindow];
    Put(p, Cells(uint32_t(p.bytes.size())) - 1, 1, out);
  }

  // How long the oldest picture on its way has been.
  int64_t oldest_us(int64_t now) const {
    if (done_ == seq_) return 0;
    const Picture& p = ring_[(done_ + 1) % kWindow];
    return p.seq == done_ + 1 ? now - p.sent : now - ring_[(seq_ + 1) % kWindow].sent;
  }
  uint64_t written() const { return written_; }
  uint64_t unacked() const { return written_ - acked_; }
  int64_t rtt_us() const { return rtt_us_; }
  int64_t min_rtt_us() const { return min_rtt_us_; }
  uint32_t pictures() const { return seq_; }
  uint64_t resent() const { return resent_; }   // cells

 private:
  struct Picture {
    uint32_t seq = 0;
    uint8_t config = 0;
    int64_t sent = 0, resent = 0;
    uint64_t written = 0;
    std::vector<uint8_t> bytes;
  };
  template <typename Out>
  void Put(const Picture& p, uint32_t first, uint32_t count, Out&& out) {
    const Head h{token_, kData, p.config, uint16_t(first), p.seq, uint32_t(p.bytes.size())};
    const size_t at = size_t(first) * kCell, n = std::min(size_t(count) * kCell, p.bytes.size() - at);
    std::memcpy(datagram_, &h, sizeof h);
    std::memcpy(datagram_ + sizeof h, p.bytes.data() + at, n);
    out(datagram_, sizeof h + n);
  }

  const uint64_t token_;
  Picture ring_[kWindow];
  uint32_t seq_ = 0, done_ = 0;
  uint64_t written_ = 0, acked_ = 0, resent_ = 0;
  int64_t rtt_us_ = 0, min_rtt_us_ = 0, small_until_ = 0, progress_ = 0, probed_ = 0;
  uint8_t datagram_[kLargest];
};

// Headset side. Not thread safe. `out` is called with each datagram for the PC, `show` with each whole picture.
class Receiver {
 public:
  explicit Receiver(uint64_t token) : base_(token) {}

  template <typename Out>
  void OnDatagram(const uint8_t* d, size_t size, int64_t now, Out&& out) {
    Head h;
    if (size < sizeof h) return;
    std::memcpy(&h, d, sizeof h);
    if (h.kind == kHello && h.token == base_ + h.seq && h.seq >= run_ && h.seq) {
      if (h.seq > run_) {
        run_ = h.seq;
        token_ = h.token;
        abandoned_ = false;
        pending_.clear();
        next_ = 1;
        newest_ = 0;
      }
      Reply(kHello, run_, out);
      return;
    }
    if (!run_ || h.token != token_ || abandoned_) return;
    heard_ = now;
    size -= sizeof h;
    if (h.kind != kData || !h.seq || !h.size || h.size > nlp::kMaxPayload || !size) return;
    const uint32_t cells = Cells(h.size);
    const size_t at = size_t(h.first) * kCell;
    // Whole cells, except the picture's last one.
    if (h.first >= cells || at + size > h.size || (size % kCell && at + size != h.size)) return;
    if (h.seq < next_) { Reply(kDone, next_ - 1, out); return; }   // the PC missed the answer
    if (h.seq - next_ >= kWindow) {
      if (h.seq - next_ > 0x10000) return;   // nonsense
      while (h.seq - next_ >= kWindow) GiveUp(now);
    }
    if (newest_ < h.seq) {
      for (uint32_t s = std::max(newest_ + 1, next_); s <= h.seq; s++) pending_[s].last = now;   // those before it are on their way, or lost
      newest_ = h.seq;
    }
    Picture& p = pending_[h.seq];
    if (p.bytes.empty()) {
      p.bytes.resize(h.size);
      p.have.assign(cells, false);
      p.missing = cells;
      p.config = h.config;
    } else if (p.bytes.size() != h.size) {
      return;
    }
    p.last = now;
    for (uint32_t c = h.first; c < h.first + Cells(uint32_t(size)); c++) {
      if (p.have[c]) continue;
      p.have[c] = true;
      if (!--p.missing) p.whole = now;
    }
    std::memcpy(p.bytes.data() + at, d + sizeof h, size);
    p.high = std::max(p.high, h.first + Cells(uint32_t(size)));
  }

  // After each batch of datagrams, and every few ms while busy(). `config`: StreamConfig and kVideoPath messages received.
  // `drained`: nothing is left to read (a slow decoder holds the reading up), else what seems missing may be there.
  template <typename Out, typename Show>
  void Poll(uint8_t config, bool drained, int64_t now, Out&& out, Show&& show) {
    const uint32_t before = next_;
    for (;;) {
      auto it = pending_.find(next_);
      if (it == pending_.end()) break;
      Picture& p = it->second;
      if (p.whole) {
        if (int8_t(p.config - config) > 0) break;   // made for a StreamConfig still on its way over TCP
        if (Showable(p, now)) show(p.bytes.data(), p.bytes.size());
        pending_.erase(it);
        next_++;
        continue;
      }
      bool waiting = false;
      for (auto& [s, q] : pending_) waiting = waiting || (q.whole && now - q.whole > kGiveUpUs);
      if (!waiting) break;
      GiveUp(now);
    }
    if (next_ != before) Reply(kDone, next_ - 1, out);
    if (!drained) return;
    for (auto& [s, p] : pending_) {
      if (p.whole) continue;
      // The link keeps the order: a later cell or picture shows what is lost, else silence does.
      const bool end = s < newest_ || now - p.last > kQuietUs;
      const uint32_t cells = uint32_t(p.have.size()), upto = end ? cells : p.high;
      if (now < p.ask_after) continue;
      Head h{token_, kAsk, 0, 0, s, 0};
      uint8_t d[sizeof h + 200 * sizeof(Range)];
      std::memcpy(d, &h, sizeof h);
      size_t n = sizeof h;
      auto ask = [&](uint32_t first, uint32_t count) {
        const Range r{uint16_t(first), uint16_t(count)};
        std::memcpy(d + n, &r, sizeof r);
        n += sizeof r;
      };
      if (!cells) ask(0, 0xFFFF);   // nothing of it came
      for (uint32_t c = 0; c < upto && n < sizeof d;) {
        if (p.have[c]) { c++; continue; }
        const uint32_t first = c;
        while (c < upto && !p.have[c]) c++;
        ask(first, c - first);
      }
      if (n == sizeof h) continue;
      out(d, n);
      asked_++;
      // Longer each time while nothing at all comes: in a stall no request helps, and they all arrive at its end.
      p.wait = heard_ >= p.asked ? kAskAgainUs : std::min<int64_t>(p.wait * 2, 40000);
      p.asked = now;
      p.ask_after = now + p.wait;
    }
  }

  // The PC gave UDP up: what was on its way is lost.
  void Abandon(int64_t now) {
    abandoned_ = true;
    pending_.clear();
    Break(now);
  }
  bool started() const { return run_ != 0; }   // the PC said hello
  // Whether to show a picture that came over TCP (not while one it is made from is missing, after Abandon).
  bool ShowTcp(const uint8_t* d, size_t size, int64_t now) {
    Picture p;
    p.bytes.assign(d, d + std::min(size, sizeof(nlp::VideoHeader)));
    return Showable(p, now);
  }
  bool busy() const { return !pending_.empty(); }
  // A picture was given up: a key frame is to be asked for, again and again until it comes.
  bool wants_key() const { return (seen_[0] && broken_[0]) || (seen_[1] && broken_[1]); }
  uint32_t given_up() const { return given_up_; }
  uint32_t asked() const { return asked_; }

 private:
  struct Picture {
    std::vector<uint8_t> bytes;
    std::vector<bool> have;
    uint32_t missing = 0, high = 0;
    uint8_t config = 0;
    int64_t last = 0, whole = 0, asked = 0, ask_after = 0, wait = kAskAgainUs;
  };
  template <typename Out>
  void Reply(Kind kind, uint32_t seq, Out&& out) {
    const Head h{token_, kind, 0, 0, seq, 0};
    out(reinterpret_cast<const uint8_t*>(&h), sizeof h);
  }
  void Break(int64_t now) {
    broken_[0] = broken_[1] = true;
    broken_at_ = now;
  }
  void GiveUp(int64_t now) {
    pending_.erase(next_++);
    given_up_++;
    Break(now);
  }
  // The pictures after a lost one are made from it: held back until a key frame, the last good one stays meanwhile.
  bool Showable(const Picture& p, int64_t now) {
    nlp::VideoHeader v;
    if (p.bytes.size() < sizeof v) return false;
    std::memcpy(&v, p.bytes.data(), sizeof v);
    if (v.eye > 1) return false;
    seen_[v.eye] = true;
    if ((v.flags & 1) || now - broken_at_ > kKeyValveUs) broken_[v.eye] = false;
    return !broken_[v.eye];
  }

  const uint64_t base_;
  uint64_t token_ = 0;   // of the current run
  uint32_t run_ = 0;
  std::map<uint32_t, Picture> pending_;   // from next_ to newest_
  uint32_t next_ = 1, newest_ = 0, given_up_ = 0, asked_ = 0;
  bool seen_[2] = {}, broken_[2] = {}, abandoned_ = false;
  int64_t broken_at_ = 0, heard_ = 0;
};

}  // namespace nlu
