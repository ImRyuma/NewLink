#include "keyboard_view.h"

#include <android/log.h>

#include <cstring>

#define LOGI(...) __android_log_print(ANDROID_LOG_INFO, "NewLink", __VA_ARGS__)

namespace {

// Meta's two extensions are not in the Khronos headers: what NewLink uses of them, declared here from Meta's public
// documentation and interface numbers.
constexpr const char* kTrackerExtension = "XR_META_dynamic_object_tracker";
constexpr const char* kKeyboardExtension = "XR_META_dynamic_object_keyboard";
constexpr XrStructureType kTypeTrackerCreateInfo = XrStructureType(1000288001);
constexpr XrStructureType kTypeTrackedClassesSetInfo = XrStructureType(1000288002);
constexpr XrStructureType kTypeObjectData = XrStructureType(1000288003);
constexpr XrStructureType kTypeEventTrackerCreated = XrStructureType(1000288004);
constexpr XrStructureType kTypeEventClassesSet = XrStructureType(1000288005);
constexpr XrStructureType kTypeSystemTracker = XrStructureType(1000288006);
constexpr XrSpaceComponentTypeFB kComponentObjectData = XrSpaceComponentTypeFB(1000288007);
constexpr int32_t kClassKeyboard = 1000587000;
constexpr XrStructureType kTypeSystemKeyboard = XrStructureType(1000587001);
struct SystemSupport { XrStructureType type; void* next; XrBool32 supported; };
struct TrackerCreateInfo { XrStructureType type; const void* next; };
struct TrackedClassesSetInfo { XrStructureType type; const void* next; uint32_t count; const int32_t* classes; };
struct ObjectData { XrStructureType type; void* next; int32_t object_class; };
struct EventTrackerResult { XrStructureType type; const void* next; uint64_t tracker; XrResult result; };
using CreateTracker = XrResult(XRAPI_PTR*)(XrSession, const TrackerCreateInfo*, uint64_t*);
using DestroyTracker = XrResult(XRAPI_PTR*)(uint64_t);
using SetTrackedClasses = XrResult(XRAPI_PTR*)(uint64_t, const TrackedClassesSetInfo*);
using GetObjectData = XrResult(XRAPI_PTR*)(XrSpace, ObjectData*);

constexpr float kMargin = 0.05f;   // around the keyboard, for the hands

template <typename F>
F Proc(XrInstance instance, const char* name) {
  PFN_xrVoidFunction f = nullptr;
  xrGetInstanceProcAddr(instance, name, &f);
  return reinterpret_cast<F>(f);
}

}  // namespace

void KeyboardView::PickExtensions(const std::vector<XrExtensionProperties>& exts, std::vector<const char*>* enable) {
  const char* needed[] = {kTrackerExtension, kKeyboardExtension, XR_FB_SPATIAL_ENTITY_EXTENSION_NAME,
                          XR_FB_SPATIAL_ENTITY_QUERY_EXTENSION_NAME, XR_FB_SPATIAL_ENTITY_STORAGE_EXTENSION_NAME,
                          XR_FB_SCENE_EXTENSION_NAME, XR_FB_TRIANGLE_MESH_EXTENSION_NAME};
  for (const char* n : needed) {
    bool listed = false;
    for (auto& e : exts) listed = listed || !std::strcmp(e.extensionName, n);
    if (!listed) return;
  }
  offered_ = true;
  enable->insert(enable->end(), std::begin(needed), std::end(needed));
}

void KeyboardView::Init(XrInstance instance, XrSystemId system, XrSession session) {
  instance_ = instance;
  session_ = session;
  if (!offered_) return;
  SystemSupport keyboard{kTypeSystemKeyboard, nullptr, XR_FALSE}, tracker{kTypeSystemTracker, &keyboard, XR_FALSE};
  XrSystemProperties sp{XR_TYPE_SYSTEM_PROPERTIES, &tracker};
  offered_ = XR_SUCCEEDED(xrGetSystemProperties(instance, system, &sp)) && tracker.supported && keyboard.supported;
  for (const char* f : {"xrCreateDynamicObjectTrackerMETA", "xrDestroyDynamicObjectTrackerMETA",
                        "xrSetDynamicObjectTrackedClassesMETA", "xrGetSpaceDynamicObjectDataMETA", "xrQuerySpacesFB",
                        "xrRetrieveSpaceQueryResultsFB", "xrGetSpaceComponentStatusFB", "xrSetSpaceComponentStatusFB",
                        "xrGetSpaceBoundingBox2DFB"})
    offered_ = offered_ && Proc<PFN_xrVoidFunction>(instance, f);
  LOGI("keyboard tracking: %s", offered_ ? "available" : "not on this headset");
}

void KeyboardView::Forget() {
  if (keyboard_) xrDestroySpace(keyboard_);
  keyboard_ = XR_NULL_HANDLE;
  locate_asked_ = false;
}

bool KeyboardView::Update(bool on, XrSpace space, XrTime time, int64_t now_ns, XrPosef* pose, XrExtent2Df* size) {
  if (!on || !offered_) {
    if (tracker_) {
      Forget();
      Proc<DestroyTracker>(instance_, "xrDestroyDynamicObjectTrackerMETA")(tracker_);
      LOGI("keyboard tracking: off");
    }
    tracker_ = 0;
    tracking_ = false;
    query_ = 0;
    create_after_ns_ = 0;
    return false;
  }
  if (!tracker_) {
    // Refused while keyboard tracking is off in the headset's settings, which the user may change meanwhile.
    if (now_ns < create_after_ns_) return false;
    create_after_ns_ = now_ns + 10000000000;
    TrackerCreateInfo ci{kTypeTrackerCreateInfo, nullptr};
    const XrResult r = Proc<CreateTracker>(instance_, "xrCreateDynamicObjectTrackerMETA")(session_, &ci, &tracker_);
    LOGI("keyboard tracking: started (%d)", int(r));
    if (XR_FAILED(r)) tracker_ = 0;
    return false;   // OnEvent goes on from there
  }
  if (!tracking_) return false;
  if (!keyboard_) {
    if (query_ || now_ns < query_after_ns_) return false;
    query_after_ns_ = now_ns + 1000000000;
    XrSpaceStorageLocationFilterInfoFB where{XR_TYPE_SPACE_STORAGE_LOCATION_FILTER_INFO_FB, nullptr, XR_SPACE_STORAGE_LOCATION_LOCAL_FB};
    XrSpaceComponentFilterInfoFB what{XR_TYPE_SPACE_COMPONENT_FILTER_INFO_FB, &where, kComponentObjectData};
    XrSpaceQueryInfoFB qi{XR_TYPE_SPACE_QUERY_INFO_FB};
    qi.queryAction = XR_SPACE_QUERY_ACTION_LOAD_FB;
    qi.maxResultCount = 16;
    qi.timeout = XR_NO_DURATION;
    qi.filter = reinterpret_cast<const XrSpaceFilterInfoBaseHeaderFB*>(&what);
    if (XR_FAILED(Proc<PFN_xrQuerySpacesFB>(instance_, "xrQuerySpacesFB")(
            session_, reinterpret_cast<const XrSpaceQueryInfoBaseHeaderFB*>(&qi), &query_)))
      query_ = 0;
    return false;
  }
  XrSpaceComponentStatusFB st{XR_TYPE_SPACE_COMPONENT_STATUS_FB};
  if (XR_FAILED(Proc<PFN_xrGetSpaceComponentStatusFB>(instance_, "xrGetSpaceComponentStatusFB")(
          keyboard_, XR_SPACE_COMPONENT_TYPE_LOCATABLE_FB, &st))) {
    Forget();
    return false;
  }
  if (!st.enabled || st.changePending) {
    if (!locate_asked_ && !st.changePending) {
      locate_asked_ = true;
      XrSpaceComponentStatusSetInfoFB si{XR_TYPE_SPACE_COMPONENT_STATUS_SET_INFO_FB, nullptr,
                                         XR_SPACE_COMPONENT_TYPE_LOCATABLE_FB, XR_TRUE, 0};
      XrAsyncRequestIdFB id = 0;
      if (XR_FAILED(Proc<PFN_xrSetSpaceComponentStatusFB>(instance_, "xrSetSpaceComponentStatusFB")(keyboard_, &si, &id))) Forget();
    }
    return false;
  }
  constexpr XrSpaceLocationFlags kOk = XR_SPACE_LOCATION_ORIENTATION_VALID_BIT | XR_SPACE_LOCATION_POSITION_VALID_BIT;
  XrSpaceLocation l{XR_TYPE_SPACE_LOCATION};
  XrRect2Df box{};
  if (XR_FAILED(xrLocateSpace(keyboard_, space, time, &l)) || (l.locationFlags & kOk) != kOk ||
      XR_FAILED(Proc<PFN_xrGetSpaceBoundingBox2DFB>(instance_, "xrGetSpaceBoundingBox2DFB")(session_, keyboard_, &box))) {
    LOGI("keyboard tracking: keyboard lost");
    Forget();
    return false;
  }
  // The box lies in the space's xy plane, from its lower left corner: to its middle.
  const XrQuaternionf& q = l.pose.orientation;
  const float x = box.offset.x + box.extent.width / 2, y = box.offset.y + box.extent.height / 2;
  *pose = l.pose;
  pose->position.x += (1 - 2 * (q.y * q.y + q.z * q.z)) * x + 2 * (q.x * q.y - q.w * q.z) * y;
  pose->position.y += 2 * (q.x * q.y + q.w * q.z) * x + (1 - 2 * (q.x * q.x + q.z * q.z)) * y;
  pose->position.z += 2 * (q.x * q.z - q.w * q.y) * x + 2 * (q.y * q.z + q.w * q.x) * y;
  *size = {box.extent.width + 2 * kMargin, box.extent.height + 2 * kMargin};
  return true;
}

void KeyboardView::OnEvent(const XrEventDataBuffer& ev) {
  if (!tracker_) return;
  if (ev.type == kTypeEventTrackerCreated || ev.type == kTypeEventClassesSet) {
    const auto& r = reinterpret_cast<const EventTrackerResult&>(ev);
    if (r.tracker != tracker_) return;
    LOGI("keyboard tracking: %s (%d)", ev.type == kTypeEventClassesSet ? "looking for a keyboard" : "ready", int(r.result));
    if (ev.type == kTypeEventClassesSet) {
      tracking_ = r.result == XR_SUCCESS;
    } else if (r.result != XR_SUCCESS) {
      tracker_ = 0;   // never came to life: made again later (Update)
    } else {
      TrackedClassesSetInfo si{kTypeTrackedClassesSetInfo, nullptr, 1, &kClassKeyboard};
      const XrResult s = Proc<SetTrackedClasses>(instance_, "xrSetDynamicObjectTrackedClassesMETA")(tracker_, &si);
      if (XR_FAILED(s)) LOGI("keyboard tracking: keyboards refused (%d)", int(s));
    }
  } else if (ev.type == XR_TYPE_EVENT_DATA_SPACE_QUERY_RESULTS_AVAILABLE_FB) {
    const auto& a = reinterpret_cast<const XrEventDataSpaceQueryResultsAvailableFB&>(ev);
    if (a.requestId != query_) return;
    auto retrieve = Proc<PFN_xrRetrieveSpaceQueryResultsFB>(instance_, "xrRetrieveSpaceQueryResultsFB");
    XrSpaceQueryResultsFB res{XR_TYPE_SPACE_QUERY_RESULTS_FB};
    if (XR_FAILED(retrieve(session_, query_, &res)) || !res.resultCountOutput) return;
    std::vector<XrSpaceQueryResultFB> found(res.resultCountOutput);
    res.resultCapacityInput = uint32_t(found.size());
    res.results = found.data();
    if (XR_FAILED(retrieve(session_, query_, &res))) return;
    for (uint32_t i = 0; i < res.resultCountOutput; i++) {
      ObjectData d{kTypeObjectData, nullptr, 0};
      if (!keyboard_ && XR_SUCCEEDED(Proc<GetObjectData>(instance_, "xrGetSpaceDynamicObjectDataMETA")(found[i].space, &d)) &&
          d.object_class == kClassKeyboard) {
        keyboard_ = found[i].space;
        LOGI("keyboard tracking: keyboard found");
      } else {
        xrDestroySpace(found[i].space);
      }
    }
  } else if (ev.type == XR_TYPE_EVENT_DATA_SPACE_QUERY_COMPLETE_FB) {
    if (reinterpret_cast<const XrEventDataSpaceQueryCompleteFB&>(ev).requestId == query_) query_ = 0;
  }
}
