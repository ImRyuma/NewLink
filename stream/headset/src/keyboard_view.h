// Where the physical keyboard is, for the window that shows it through the passthrough: XR_META_dynamic_object_tracker
// and XR_META_dynamic_object_keyboard (Quest 3 and 3S, Horizon OS 72 and later, with keyboard tracking on in the
// headset's settings). They replace XR_FB_keyboard_tracking, which today's Quest systems no longer list. Needs Meta's
// spatial data permission; tracks only while it is switched on.
#pragma once
#include <openxr/openxr.h>

#include <cstdint>
#include <vector>

class KeyboardView {
 public:
  void PickExtensions(const std::vector<XrExtensionProperties>& exts, std::vector<const char*>* enable);
  void Init(XrInstance instance, XrSystemId system, XrSession session);
  bool available() const { return offered_; }
  // Once per frame: starts or stops the tracking as `on` says. True while a keyboard is seen: the rectangle to show,
  // the keyboard and a margin around it (its centre's pose in `space`, x along its keys; metres).
  bool Update(bool on, XrSpace space, XrTime time, int64_t now_ns, XrPosef* pose, XrExtent2Df* size);
  void OnEvent(const XrEventDataBuffer& ev);

 private:
  void Forget();   // the keyboard found, to look for one again

  XrInstance instance_ = XR_NULL_HANDLE;
  XrSession session_ = XR_NULL_HANDLE;
  bool offered_ = false;
  uint64_t tracker_ = 0;       // XrDynamicObjectTrackerMETA
  bool tracking_ = false;      // it looks for keyboards
  int64_t create_after_ns_ = 0, query_after_ns_ = 0;
  XrAsyncRequestIdFB query_ = 0;
  XrSpace keyboard_ = XR_NULL_HANDLE;
  bool locate_asked_ = false;
};
