// A newer version of this app sent by the paired PC (nl_control.h, kUpdateOffer): checks the offer, then writes the APK
// and checks it. Plain C++, tested on the PC (stream/tools/update_test.cpp).
#pragma once
#include <cstdio>
#include <cstring>
#include <string>

#include "../../src/nl_auth.h"
#include "../../src/nl_control.h"

class UpdateFile {
 public:
  enum Result { kMore, kDone, kBad };

  UpdateFile() = default;
  UpdateFile(const UpdateFile&) = delete;
  UpdateFile& operator=(const UpdateFile&) = delete;
  ~UpdateFile() { Close(); }

  // Whether the paired PC (its key and this connection's nonces) made this offer, for a version newer than `installed`.
  static bool Genuine(const nlc::UpdateOffer& o, uint32_t installed, const uint8_t key[32], const uint8_t pc_nonce[16],
                      const uint8_t hs_nonce[16]) {
    const nla::Part parts[4] = {{"nlc-update", 10}, {pc_nonce, 16}, {hs_nonce, 16}, {&o, offsetof(nlc::UpdateOffer, mac)}};
    uint8_t mac[32];
    nla::Hmac(key, 32, parts, 4, mac);
    return nla::Equal(mac, o.mac, 32) && o.version_code > installed && o.size && o.size <= nlc::kMaxUpdate;
  }

  bool Begin(const nlc::UpdateOffer& o, const std::string& path) {
    Close();
    offer_ = o;
    path_ = path;
    got_ = 0;
    hash_.Reset();
    file_ = std::fopen(path.c_str(), "wb");
    return file_ != nullptr;
  }

  // One kUpdateData message. kBad: the file is gone; kDone: it is whole and is the one offered.
  Result Add(const uint8_t* data, size_t n) {
    uint32_t offset;
    if (!file_ || n <= sizeof offset) return Fail();
    std::memcpy(&offset, data, sizeof offset);
    if (offset != got_) return kMore;   // the end of a transfer given up before this one
    data += sizeof offset;
    n -= sizeof offset;
    if (n > offer_.size - got_ || std::fwrite(data, 1, n, file_) != n) return Fail();
    hash_.Update(data, n);
    got_ += uint32_t(n);
    if (got_ < offer_.size) return kMore;
    uint8_t sum[32];
    hash_.Final(sum);
    const bool written = std::fclose(file_) == 0;
    file_ = nullptr;
    return written && nla::Equal(sum, offer_.sha256, 32) ? kDone : Fail();
  }

  Result Fail() {
    Close();
    std::remove(path_.c_str());
    return kBad;
  }
  int percent() const { return offer_.size ? int(uint64_t(got_) * 100 / offer_.size) : 0; }

 private:
  void Close() {
    if (file_) std::fclose(file_);
    file_ = nullptr;
  }
  nlc::UpdateOffer offer_{};
  std::string path_;
  std::FILE* file_ = nullptr;
  uint32_t got_ = 0;
  nla::Sha256 hash_;
};
