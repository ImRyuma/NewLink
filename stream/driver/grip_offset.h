// Where SteamVR's Touch frame (the one its controller render models are drawn from) sits in the OpenXR grip pose each
// maker's headset gives. Constants only, so stream/tools/hand_test.cpp checks them.
#pragma once

struct GripOffset {
  float yaw, pitch;   // degrees about y, then x
  float p[3];         // metres, before the turn
  float back;         // metres along z, after it
};

// side 0 left, 1 right (mirrored).
//
// PICO, as ALVR streams PICO 4 controllers: its client moves the grip by (-1, -3.5, 0) cm turned 6 degrees about y then
// -6 degrees about x (alvr/client_openxr/src/interaction.rs), its server by 11 cm back along z
// (alvr/session/src/settings.rs). With the 20.6 degrees of the render models' own "openxr_grip", PICO's controllers
// drifted from the hands as they turned.
//
// HTC VIVE (Focus 3 profile): 12 cm along the handle, not turned. Bracketed by a tester on a VIVE XR Elite by touching
// the two rings together: at 13 cm (ALVR's) the drawn rings went into each other, at 9.7 cm (the "handgrip" of SteamVR's
// model) they were apart. The headset app's own model follows (kViveGripFix in stream/headset/src/main.cpp).
//
// Quest: the 20.6 degrees of "openxr_grip", which describes Meta's own controllers. Fitted on five passthrough pictures
// from a Quest 3 with Touch Pro, where the real controller shows next to the drawn ones: this is about 4 mm from it, PICO's
// offset 18 mm and ALVR's for Quest 9 mm. Not measured on the other Touch controllers. The headset app's
// own models follow (QuestGripFix in stream/headset/src/main.cpp).
inline GripOffset GripOffsetOf(int side, bool vive, bool quest) {
  const float m = side == 0 ? 1.0f : -1.0f;
  if (vive) return {0, 0, {0, 0, 0}, -0.12f};
  if (quest) return {0, -20.6f, {0, 0.0042f, -0.0072f}, -0.113f};
  return {6.0f * m, -6.0f, {-0.01f * m, -0.035f, 0}, -0.11f};
}
