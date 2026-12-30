// Checks how the headset app takes a newer version of itself from the PC (headset/src/update.h). The PC's half is
// tests/headset-control.test.js, which makes the same offer.
// Build: stream/build.ps1 -Targets update_test.
#include <cstdio>
#include <cstring>
#include <vector>

#include "../headset/src/update.h"

static int failures = 0;
static void Check(bool ok, const char* what) {
  if (!ok) failures++;
  std::printf("%s %s\n", ok ? "ok    " : "FAILED", what);
}

static std::vector<uint8_t> Piece(uint32_t offset, const std::vector<uint8_t>& apk, size_t n) {
  std::vector<uint8_t> m(4 + n);
  std::memcpy(m.data(), &offset, 4);
  std::memcpy(m.data() + 4, apk.data() + offset, n);
  return m;
}

int main() {
  std::vector<uint8_t> apk(10000);
  for (size_t i = 0; i < apk.size(); i++) apk[i] = uint8_t(i * 7);
  uint8_t key[32], pc[16], hs[16];
  std::memset(key, 0x42, 32);
  std::memset(pc, 3, 16);
  std::memset(hs, 4, 16);
  nlc::UpdateOffer o{};
  o.version_code = 70;
  o.size = uint32_t(apk.size());
  std::strcpy(o.version, "0.1.69");
  nla::Sha256 h;
  h.Update(apk.data(), apk.size());
  h.Final(o.sha256);
  // The PC's MAC for this offer, as tests/headset-control.test.js checks it.
  const char* hex = "b5b4c5f7e5b1e1a2cad2cc47415415fc62f795113e526d1a72ba65ab99c1dc51";
  for (int i = 0; i < 32; i++) { unsigned v = 0; std::sscanf(hex + 2 * i, "%2x", &v); o.mac[i] = uint8_t(v); }

  Check(UpdateFile::Genuine(o, 69, key, pc, hs), "the PC's offer is taken");
  Check(!UpdateFile::Genuine(o, 70, key, pc, hs), "the same version is not");
  Check(!UpdateFile::Genuine(o, 71, key, pc, hs), "nor an older one");
  Check(!UpdateFile::Genuine(o, 69, key, pc, pc), "nor an offer from another connection");
  nlc::UpdateOffer bad = o;
  bad.sha256[0] ^= 1;
  Check(!UpdateFile::Genuine(bad, 69, key, pc, hs), "nor one changed on the way");
  key[0] ^= 1;
  Check(!UpdateFile::Genuine(o, 69, key, pc, hs), "nor one from a PC with another key");

  const char* path = "update_test.tmp";
  auto exists = [&] { std::FILE* f = std::fopen(path, "rb"); if (f) std::fclose(f); return f != nullptr; };
  auto send = [&](UpdateFile& u, const std::vector<uint8_t>& from) {
    UpdateFile::Result r = UpdateFile::kMore;
    for (size_t at = 0; at < from.size() && r == UpdateFile::kMore; at += 4092) {
      const auto m = Piece(uint32_t(at), from, std::min<size_t>(4092, from.size() - at));
      r = u.Add(m.data(), m.size());
    }
    return r;
  };
  {
    UpdateFile u;
    Check(u.Begin(o, path), "the file opens");
    const auto late = Piece(4092, apk, 100);
    Check(u.Add(late.data(), late.size()) == UpdateFile::kMore && u.percent() == 0, "pieces of an earlier transfer are skipped");
    Check(send(u, apk) == UpdateFile::kDone && u.percent() == 100 && exists(), "a whole transfer is kept");
    auto broken = apk;
    broken[5000] ^= 1;
    Check(u.Begin(o, path) && send(u, broken) == UpdateFile::kBad && !exists(), "a corrupted one is deleted");
    auto longer = apk;
    longer.resize(20000);
    Check(u.Begin(o, path) && u.Add(Piece(0, longer, 15000).data(), 15004) == UpdateFile::kBad && !exists(), "one longer than offered too");
    const uint32_t zero = 0;
    Check(u.Begin(o, path) && u.Add(reinterpret_cast<const uint8_t*>(&zero), 4) == UpdateFile::kBad && !exists(), "the PC's refusal ends it");
    Check(u.Add(Piece(0, apk, 10).data(), 14) == UpdateFile::kBad, "nothing is written when nothing was asked");
  }
  return failures ? 1 : 0;
}
