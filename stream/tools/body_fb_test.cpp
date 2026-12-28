// body_fb_test: checks that Meta's body joints become the PC's body joints (headset/src/body_fb.h). Meta's joints are
// made from the axes they have in a T-pose; each must come out with XR_BD_body_tracking's axes, and turn with the body.
#include <cmath>
#include <cstdio>
#include <vector>

#include "../headset/src/body_fb.h"

static int failures = 0;
static void Check(bool ok, const char* what) {
  std::printf("%s  %s\n", ok ? "ok  " : "FAIL", what);
  if (!ok) failures++;
}

struct Axes { XrVector3f x, y, z; };   // a joint's axes in the body: x to the right, y up, z to the back
constexpr XrVector3f kRight{1, 0, 0}, kLeft{-1, 0, 0}, kUp{0, 1, 0}, kDown{0, -1, 0}, kBack{0, 0, 1}, kFront{0, 0, -1};

static XrQuaternionf Mul(const XrQuaternionf& a, const XrQuaternionf& b) {
  return {a.w * b.x + a.x * b.w + a.y * b.z - a.z * b.y, a.w * b.y - a.x * b.z + a.y * b.w + a.z * b.x,
          a.w * b.z + a.x * b.y - a.y * b.x + a.z * b.w, a.w * b.w - a.x * b.x - a.y * b.y - a.z * b.z};
}
static XrVector3f Rotate(const XrQuaternionf& q, const XrVector3f& v) {
  const XrQuaternionf r = Mul(Mul(q, {v.x, v.y, v.z, 0}), {-q.x, -q.y, -q.z, q.w});
  return {r.x, r.y, r.z};
}
static bool Near(const XrVector3f& a, const XrVector3f& b) {
  return std::fabs(a.x - b.x) + std::fabs(a.y - b.y) + std::fabs(a.z - b.z) < 1e-4f;
}
// The orientation with these axes, all along the body's: one of the 24 made of quarter turns.
static XrQuaternionf FromAxes(const Axes& a) {
  for (int x = -2; x <= 2; x++) for (int y = -2; y <= 2; y++) for (int z = -2; z <= 2; z++) for (int w = -2; w <= 2; w++) {
    const float n = std::sqrt(float(x * x + y * y + z * z + w * w));
    if (n == 0) continue;
    const XrQuaternionf q{x / n, y / n, z / n, w / n};
    if (Near(Rotate(q, kRight), a.x) && Near(Rotate(q, kUp), a.y) && Near(Rotate(q, kBack), a.z)) return q;
  }
  Check(false, "the axes are right-handed");
  return {0, 0, 0, 1};
}

struct Case { uint32_t fb, bd; Axes axes; };
static const Case kCases[] = {   // along each limb, x points out on the right side and in on the left one
    {1, 0, {kDown, kFront, kRight}},    {5, 9, {kDown, kFront, kRight}},      // hips, chest
    {10, 16, {kRight, kFront, kUp}},    {15, 17, {kRight, kBack, kDown}},     // upper arms
    {11, 18, {kRight, kFront, kUp}},    {16, 19, {kRight, kBack, kDown}},     // forearms
    {19, 20, {kRight, kDown, kFront}},  {45, 21, {kRight, kUp, kBack}},       // wrists
    {70, 1, {kUp, kBack, kRight}},      {77, 2, {kDown, kFront, kRight}},     // thighs
    {71, 4, {kUp, kBack, kRight}},      {78, 5, {kDown, kFront, kRight}},     // shins
    {73, 7, {kFront, kUp, kRight}},     {80, 8, {kBack, kDown, kRight}},      // feet
};

// The body turned by `turn`: every joint must come out turned by it, at its place.
static void Turned(const XrQuaternionf& turn, const char* what) {
  std::vector<XrBodyJointLocationFB> in(XR_FULL_BODY_JOINT_COUNT_META);
  for (const Case& c : kCases) {
    in[c.fb].locationFlags = 0xF;
    in[c.fb].pose.orientation = Mul(turn, FromAxes(c.axes));
    in[c.fb].pose.position = {float(c.fb), 1, 2};
  }
  nlp::Body b{};
  const int valid = BodyFromFb(in.data(), uint32_t(in.size()), &b);
  bool rot = true, pos = true;
  for (const Case& c : kCases) {
    const float* p = b.joints[c.bd].pose;
    rot = rot && std::fabs(p[0] * turn.x + p[1] * turn.y + p[2] * turn.z + p[3] * turn.w) > 0.9999f;
    pos = pos && p[4] == float(c.fb) && p[5] == 1 && p[6] == 2;
  }
  Check(valid == 14 && rot && pos, what);
}

int main() {
  Turned({0, 0, 0, 1}, "T-pose: every joint has x right, y up, z back");
  Turned({0, 0.38268343f, 0, 0.92387953f}, "body turned 45 degrees: the joints turn with it");
  Turned({0.25881905f, 0, 0, 0.96592583f}, "body leaning 30 degrees: the joints lean with it");

  std::vector<XrBodyJointLocationFB> in(XR_FULL_BODY_JOINT_COUNT_META);
  for (auto& j : in) { j.locationFlags = 0xF; j.pose.orientation.w = 1; }
  nlp::Body b{};
  Check(BodyFromFb(in.data(), XR_BODY_JOINT_COUNT_FB, &b) == 8 && b.joints[XR_BODY_JOINT_LEFT_ANKLE_BD].flags == 0 &&
            b.joints[XR_BODY_JOINT_LEFT_WRIST_BD].flags == 0xF, "without the full body set, the legs are not valid");
  in[XR_BODY_JOINT_CHEST_FB].locationFlags = 0;
  Check(BodyFromFb(in.data(), XR_FULL_BODY_JOINT_COUNT_META, &b) == 13 && b.joints[XR_BODY_JOINT_SPINE3_BD].flags == 0,
        "a joint Meta loses is not valid");
  std::printf(failures ? "%d FAILED\n" : "all passed\n", failures);
  return failures;
}
