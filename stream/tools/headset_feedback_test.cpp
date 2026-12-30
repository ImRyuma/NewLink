// headset_feedback_test: checks desktop/headset_feedback.h, what the OpenXR runtime's server makes of the headset's
// statistics: when it leaves out a picture, and where it puts the controllers.
#include "../desktop/headset_feedback.h"

#include <cmath>
#include <cstdio>
#include <cstring>

static int failures = 0;
static void Check(bool ok, const char* what) {
  std::printf("%s  %s\n", ok ? "ok  " : "FAIL", what);
  if (!ok) failures++;
}

static bool Near(const float* p, std::initializer_list<float> want) {
  for (float w : want)
    if (std::fabs(*p++ - w) > 1e-4f) return false;
  return true;
}

int main() {
  const double frame = 1000.0 / 90;
  newlink::QueueDrain drain;
  Check(!drain.OnStats(6, frame, 1000), "pictures shown at the first display frame: none left out");
  Check(!drain.OnStats(14, frame, 2000), "a picture waits, but the right eye would be late a frame earlier: none left out");
  Check(drain.OnStats(18, frame, 3000), "a picture always waits: one left out");
  Check(!drain.OnStats(18, frame, 4000) && !drain.OnStats(18, frame, 12000), "not another one right after");
  Check(drain.OnStats(18, frame, 13000), "another one 10 s later");

  // At (1, 1, 0), pointing ahead from 10 cm in front of the grip.
  nlp::ControllerState still{};
  still.flags = 7;
  const float grip[7] = {0, 0, 0, 1, 1, 1, 0}, aim[7] = {0, 0, 0, 1, 1, 1, -0.1f};
  std::memcpy(still.pose, grip, sizeof grip);
  std::memcpy(still.aim, aim, sizeof aim);

  nlp::ControllerState c = still;
  c.linear_velocity[0] = 2;
  newlink::PredictController(c, 0.05f);
  Check(Near(c.pose, {0, 0, 0, 1, 1.1f, 1, 0}) && Near(c.aim, {0, 0, 0, 1, 1.1f, 1, -0.1f}), "2 m/s for 50 ms: 10 cm further");

  c = still;
  c.angular_velocity[1] = 3.14159265f / 2 / 0.05f;   // a quarter turn to the left in 50 ms
  newlink::PredictController(c, 0.05f);
  Check(Near(c.pose, {0, 0.70711f, 0, 0.70711f, 1, 1, 0}), "a quarter turn: the grip turns in place");
  Check(Near(c.aim, {0, 0.70711f, 0, 0.70711f, 0.9f, 1, 0}), "a quarter turn: the aim turns around it, to the left");

  c = still;
  c.pose[1] = std::sin(0.5f);   // already turned to the left: the turn adds up in the room's axes
  c.pose[3] = std::cos(0.5f);
  c.angular_velocity[0] = 2;
  newlink::PredictController(c, 0.05f);
  const float s = std::sin(0.05f), k = std::cos(0.05f);
  Check(Near(c.pose, {s * std::cos(0.5f), k * std::sin(0.5f), s * std::sin(0.5f), k * std::cos(0.5f), 1, 1, 0}),
        "a controller that points elsewhere turns in the room's axes");

  c = still;
  c.linear_velocity[1] = 0.02f;
  c.angular_velocity[2] = 0.08f;
  newlink::PredictController(c, 0.05f);
  Check(!std::memcmp(c.pose, still.pose, sizeof c.pose) && !std::memcmp(c.aim, still.aim, sizeof c.aim),
        "held still: does not move");

  c = still;
  c.linear_velocity[0] = 0.02f;
  c.angular_velocity[1] = 3.14159265f / 2 / 0.05f;
  newlink::PredictController(c, -0.05f);
  Check(Near(c.pose, {0, -0.70711f, 0, 0.70711f, 0.999f, 1, 0}) && Near(c.aim, {0, -0.70711f, 0, 0.70711f, 1.099f, 1, 0}),
        "less prediction: back along the motion, slow motion included");

  c = still;
  c.linear_velocity[0] = 2;
  c.flags = 3;
  newlink::PredictController(c, 0.05f);
  Check(!std::memcmp(c.pose, still.pose, sizeof c.pose), "velocity unknown: does not move");

  // A PICO grip pose, corrected as for a Touch controller afterwards, is where the SteamVR driver's correction puts it.
  using namespace DirectX;
  for (int side = 0; side < 2; side++) {
    const float m = side ? -1.0f : 1.0f;
    c = still;
    XMStoreFloat4(reinterpret_cast<XMFLOAT4*>(c.pose), XMQuaternionRotationRollPitchYaw(0.7f, -0.4f, 1.1f));
    c.angular_velocity[2] = 1;
    const auto matrix = [](const float* p) {
      return XMMatrixRotationQuaternion(XMVectorSet(p[0], p[1], p[2], p[3])) * XMMatrixTranslation(p[4], p[5], p[6]);
    };
    const auto degrees = [](float a) { return XMConvertToRadians(a); };
    const XMMATRIX driver = XMMatrixRotationX(degrees(-6)) * XMMatrixRotationY(degrees(6 * m)) *
                            XMMatrixTranslation(-0.01f * m, -0.035f, 0) * matrix(c.pose);
    newlink::PicoGripToTouch(c, side == 1);
    const XMMATRIX ours = XMMatrixRotationX(degrees(-15)) * XMMatrixTranslation(-0.005f * m, -0.005f, 0) * matrix(c.pose);
    bool same = true;
    for (int row = 0; row < 4; row++)
      same &= XMVector4NearEqual(ours.r[row], driver.r[row], XMVectorReplicate(3e-4f));
    Check(same, side ? "PICO's right grip pose: a Touch controller's" : "PICO's left grip pose: a Touch controller's");
    Check(std::fabs(c.linear_velocity[0] + (c.pose[5] - 1)) < 1e-5f && std::fabs(c.linear_velocity[1] - (c.pose[4] - 1)) < 1e-5f,
          "its velocity is that of the new place");
  }

  std::printf(failures ? "%d FAILED\n" : "all passed\n", failures);
  return failures ? 1 : 0;
}
