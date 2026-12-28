// What the streaming server needs from a hardware video encoder. Implementations: MfEncoder (Media Foundation, the GPU
// vendor's encoder MFT), NvencEncoder (NVIDIA's own API) and D3d12Encoder (Direct3D 12 video encoding). The last two
// vary the quality across the picture with a QP map.
#pragma once
#include <d3d11.h>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace newlink {

struct EncoderConfig {
  int width = 1472, height = 1472;
  int fps = 90;
  int bitrate_kbps = 60000;
  bool hevc = true;
  // Lowest quantizer the encoder may use (0: the encoder's own). See server.h min_qp.
  int min_qp = 0;
  // HEVC Main10 from P010 input (the converter's ten_bit): smoother gradients in dark scenes, at the same encoding
  // cost. Ignored for H.264.
  bool ten_bit = false;
  // Encoders with a QP map (HasQualityZone): quantizer offsets of the sharp zone and of the picture's borders (SetZone). Negative: more detail.
  int zone_qp = -3, edge_qp = 3;
  // NVENC preset, 1 (fastest) to 7 (best quality). Ignored by the other encoders.
  int nvenc_preset = 1;
};

class VideoEncoder {
 public:
  virtual ~VideoEncoder() = default;
  // Encodes one NV12 (P010 with ten_bit) texture of width x height. Output: Annex-B access unit, parameter sets
  // included on key frames.
  virtual bool Encode(ID3D11Texture2D* frame, int64_t time_100ns, bool key_frame, std::vector<uint8_t>& out) = 0;
  virtual bool SetBitrate(int kbps) = 0;   // during encoding (adaptive bitrate); false if the encoder refused it
  virtual std::string name() const = 0;
  // Filler data the encoder made and NewLink dropped since the last call, in bytes.
  virtual size_t TakeDroppedBytes() { return 0; }
  // Whether the encoder can spend more bits in one zone of the picture (SetZone).
  virtual bool HasQualityZone() const { return false; }
  // The sharp zone of the next frames, in fractions of the picture (x from the left, y from the top). An empty zone
  // (x1 <= x0) turns it off: the same quality everywhere. The offsets replace EncoderConfig's from then on.
  virtual void SetZone(float x0, float y0, float x1, float y1, int zone_qp, int edge_qp) {}
  // Called by Encode (NVENC in asynchronous mode only) once the picture is queued and before waiting for it, so that
  // timing the GPU's work on the picture does not delay the encoder. Must return before long.
  std::function<void()> on_queued;
};

// The QP map of a sharp zone (SetZone: x0, y0, x1, y1 in fractions of the picture): zone_qp inside it, edge_qp far
// from it, 0 everywhere when the zone is empty. A slow, smooth fall: -4 to 6 in a straight line over a quarter of the
// picture lost 7 dB from the zone's very edge on, seen as a circle in detailed scenes; this one loses 3 dB further out. One value per block of
// block pixels, map_w x map_h blocks in raster order.
inline void BuildZoneQpMap(const EncoderConfig& c, const float zone[4], int block, int map_w, int map_h, int8_t* map) {
  const bool on = zone[2] > zone[0] && zone[3] > zone[1];
  for (int by = 0; by < map_h; ++by)
    for (int bx = 0; bx < map_w; ++bx) {
      int q = 0;
      if (on) {
        const float u = (bx + 0.5f) * block / float(c.width), v = (by + 0.5f) * block / float(c.height);
        // The ellipse inside the zone's box: a square of better quality showed its edges.
        const float hx = (zone[2] - zone[0]) / 2, hy = (zone[3] - zone[1]) / 2;
        const float out = std::hypot((u - zone[0]) / hx - 1, (v - zone[1]) / hy - 1) - 1;
        const float x = std::clamp(out * std::min(hx, hy) / 0.45f, 0.0f, 1.0f), t = x * x * (3 - 2 * x);
        q = int(std::lround(c.zone_qp + (c.edge_qp - c.zone_qp) * t));
      }
      map[size_t(by) * size_t(map_w) + size_t(bx)] = int8_t(std::clamp(q, -51, 51));
    }
}

// The outline of BuildZoneQpMap's best quality, as dots to paint on a picture of size x size pixels. Returns how many
// of them are in the picture.
constexpr int kZoneDots = 48;
inline int ZoneDots(const float zone[4], int size, D3D11_RECT out[kZoneDots]) {
  const long r = std::max(2, size / 500);
  int n = 0;
  for (int i = 0; i < kZoneDots; ++i) {
    const float a = 6.2831853f * i / kZoneDots;
    const long x = std::lround(((zone[0] + zone[2]) + (zone[2] - zone[0]) * std::cos(a)) / 2 * size);
    const long y = std::lround(((zone[1] + zone[3]) + (zone[3] - zone[1]) * std::sin(a)) / 2 * size);
    if (x >= r && y >= r && x + r <= size && y + r <= size) out[n++] = {x - r, y - r, x + r, y + r};
  }
  return n;
}

}  // namespace newlink
