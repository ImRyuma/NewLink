// MIT License
//
// Copyright(c) 2022-2024 Matthieu Bucchianeri
//
// Permission is hereby granted, free of charge, to any person obtaining a copy
// of this softwareand associated documentation files(the "Software"), to deal
// in the Software without restriction, including without limitation the rights
// to use, copy, modify, merge, publish, distribute, sublicense, and /or sell
// copies of the Software, and to permit persons to whom the Software is
// furnished to do so, subject to the following conditions :
//
// The above copyright noticeand this permission notice shall be included in all
// copies or substantial portions of the Software.
//
// THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
// IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
// FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT.IN NO EVENT SHALL THE
// AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
// LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
// OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
// SOFTWARE.
//
// NewLink: forked from VirtualDesktop-OpenXR (VDXR, https://github.com/mbucchia/VirtualDesktop-OpenXR), itself a fork
// of PimaxXR. Modified for NewLink: LibOVR removed, the runtime talks to the NewLink server (server_link.h).

#include "pch.h"

#include "log.h"
#include "runtime.h"
#include "utils.h"
#include "version.h"

namespace newlink_openxr {

    using namespace newlink_openxr::utils;
    using namespace newlink_openxr::log;

    const std::string RuntimePrettyName = "NewLink OpenXR - v" + std::to_string(RuntimeVersionMajor) + "." +
                                          std::to_string(RuntimeVersionMinor) + "." +
                                          std::to_string(RuntimeVersionPatch);

    OpenXrRuntime::OpenXrRuntime() {
        const auto runtimeVersion =
            xr::ToString(XR_MAKE_VERSION(RuntimeVersionMajor, RuntimeVersionMinor, RuntimeVersionPatch));
        TraceLoggingWrite(g_traceProvider, "NewLinkOpenXR", TLArg(runtimeVersion.c_str(), "Version"));

        QueryPerformanceFrequency(&m_qpcFrequency);

        initializeExtensionsTable();
    }

    OpenXrRuntime::~OpenXrRuntime() {
        // Destroy actionset and actions (tied to the instance).
        for (auto action : m_actionsForCleanup) {
            Action* xrAction = (Action*)action;
            delete xrAction;
        }
        for (auto actionSet : m_actionSets) {
            ActionSet* xrActionSet = (ActionSet*)actionSet;
            delete xrActionSet;
        }

        if (m_sessionCreated) {
            // TODO: Ideally we do not invoke OpenXR public APIs to avoid confusing event tracing and possible
            // deadlocks.
            xrDestroySession((XrSession)1);
        }

        m_server.Close();
        for (HANDLE handle : {m_gpuSubmitted, m_gpuReached, m_gpuFinished, m_gpuTimer}) {
            if (handle) {
                CloseHandle(handle);
            }
        }
    }

    // https://www.khronos.org/registry/OpenXR/specs/1.0/html/xrspec.html#xrGetInstanceProcAddr
    XrResult OpenXrRuntime::xrGetInstanceProcAddr(XrInstance instance, const char* name, PFN_xrVoidFunction* function) {
        TraceLoggingWrite(g_traceProvider,
                          "xrGetInstanceProcAddr",
                          TLXArg(instance, "Instance"),
                          TLArg(name, "Name"),
                          TLPArg(function, "Function"));

        XrResult result = XR_ERROR_FUNCTION_UNSUPPORTED;
        const std::string_view apiName(name);
        if (apiName == "xrLocateSpaces" && m_apiMinor < 1) {
            // This function is only supported in OpenXR 1.1. Otherwise, use KHR_locate_spaces in OpenXR 1.0.
        } else {
            result = OpenXrApi::xrGetInstanceProcAddr(instance, name, function);
        }

        TraceLoggingWrite(
            g_traceProvider, "xrGetInstanceProcAddr", TLPArg(function ? *function : nullptr, "RuntimeFunction"));

        return result;
    }

    // https://www.khronos.org/registry/OpenXR/specs/1.0/html/xrspec.html#xrEnumerateInstanceExtensionProperties
    XrResult OpenXrRuntime::xrEnumerateInstanceExtensionProperties(const char* layerName,
                                                                   uint32_t propertyCapacityInput,
                                                                   uint32_t* propertyCountOutput,
                                                                   XrExtensionProperties* properties) {
        TraceLoggingWrite(g_traceProvider,
                          "xrEnumerateInstanceExtensionProperties",
                          TLArg(layerName, "LayerName"),
                          TLArg(propertyCapacityInput, "PropertyCapacityInput"));

        if (propertyCapacityInput && propertyCapacityInput < m_extensionsTable.size()) {
            return XR_ERROR_SIZE_INSUFFICIENT;
        }

        *propertyCountOutput = (uint32_t)m_extensionsTable.size();
        if (propertyCapacityInput && properties) {
            for (uint32_t i = 0; i < *propertyCountOutput; i++) {
                if (properties[i].type != XR_TYPE_EXTENSION_PROPERTIES) {
                    return XR_ERROR_VALIDATION_FAILURE;
                }
                _snprintf_s(properties[i].extensionName,
                            sizeof(properties[0].extensionName),
                            _TRUNCATE,
                            "%s",
                            m_extensionsTable[i].extensionName);
                properties[i].extensionVersion = m_extensionsTable[i].extensionVersion;
            }
        }

        return XR_SUCCESS;
    }

    // https://www.khronos.org/registry/OpenXR/specs/1.0/html/xrspec.html#xrCreateInstance
    XrResult OpenXrRuntime::xrCreateInstance(const XrInstanceCreateInfo* createInfo, XrInstance* instance) {
        if (createInfo->type != XR_TYPE_INSTANCE_CREATE_INFO) {
            return XR_ERROR_VALIDATION_FAILURE;
        }

        {
            char path[_MAX_PATH];
            GetModuleFileNameA(nullptr, path, sizeof(path));
            std::filesystem::path fullPath(path);
            m_exeName = fullPath.filename().string();
        }

        TraceLoggingWrite(g_traceProvider,
                          "xrCreateInstance",
                          TLArg(m_exeName.c_str(), "ExeName"),
                          TLArg(xr::ToString(createInfo->applicationInfo.apiVersion).c_str(), "ApiVersion"),
                          TLArg(createInfo->applicationInfo.applicationName, "ApplicationName"),
                          TLArg(createInfo->applicationInfo.engineName, "EngineName"));

        // We only support one concurrent instance.
        if (m_instanceCreated) {
            return XR_ERROR_LIMIT_REACHED;
        }

        m_applicationName = createInfo->applicationInfo.applicationName;
        Log("Application: %s (%s); Engine: %s\n",
            m_applicationName.c_str(),
            m_exeName.c_str(),
            createInfo->applicationInfo.engineName);
        Log("Application requests API version %d.%d.%d\n",
            XR_VERSION_MAJOR(createInfo->applicationInfo.apiVersion),
            XR_VERSION_MINOR(createInfo->applicationInfo.apiVersion),
            XR_VERSION_PATCH(createInfo->applicationInfo.apiVersion));

        m_apiMinor = XR_VERSION_MINOR(createInfo->applicationInfo.apiVersion);
        if (XR_VERSION_MAJOR(createInfo->applicationInfo.apiVersion) != 1 || m_apiMinor > 1) {
            return XR_ERROR_API_VERSION_UNSUPPORTED;
        }

        for (uint32_t i = 0; i < createInfo->enabledApiLayerCount; i++) {
            Log("Requested API layer: %s\n", createInfo->enabledApiLayerNames[i]);
        }

        for (uint32_t i = 0; i < createInfo->enabledExtensionCount; i++) {
            const std::string_view extensionName(createInfo->enabledExtensionNames[i]);
            Log("Requested extension: %s\n", extensionName.data());

            if (std::find_if(
                    m_extensionsTable.cbegin(), m_extensionsTable.cend(), [&extensionName](const Extension& extension) {
                        return extension.extensionName == extensionName;
                    }) == m_extensionsTable.cend()) {
                return XR_ERROR_EXTENSION_NOT_PRESENT;
            }

            registerInstanceExtension(std::string(extensionName));
        }

        // FIXME: Put application quirks below.
        HMODULE ovrPlugin;
        m_isOculusXrPlugin =
            m_applicationName.find("Oculus VR Plugin") == 0 ||
            GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, "OVRPlugin.dll", &ovrPlugin);
        m_isConformanceTest = m_applicationName == "conformance test";

        // Do this late, since it might rely on extensions being registered.
        initializeRemappingTables();

        m_instanceCreated = true;
        *instance = (XrInstance)1;

        return XR_SUCCESS;
    }

    // https://www.khronos.org/registry/OpenXR/specs/1.0/html/xrspec.html#xrDestroyInstance
    XrResult OpenXrRuntime::xrDestroyInstance(XrInstance instance) {
        TraceLoggingWrite(g_traceProvider, "xrDestroyInstance", TLXArg(instance, "Instance"));

        if (!m_instanceCreated || instance != (XrInstance)1) {
            return XR_ERROR_HANDLE_INVALID;
        }

        // The caller will destroy this class next, which will take care of all the cleanup.

        return XR_SUCCESS;
    }

    // https://www.khronos.org/registry/OpenXR/specs/1.0/html/xrspec.html#xrGetInstanceProperties
    XrResult OpenXrRuntime::xrGetInstanceProperties(XrInstance instance,
                                                    XrInstanceProperties* instanceProperties,
                                                    void* returnAddress) {
        if (instanceProperties->type != XR_TYPE_INSTANCE_PROPERTIES) {
            return XR_ERROR_VALIDATION_FAILURE;
        }

        TraceLoggingWrite(g_traceProvider, "xrGetInstanceProperties", TLXArg(instance, "Instance"));

        if (!m_instanceCreated || instance != (XrInstance)1) {
            return XR_ERROR_HANDLE_INVALID;
        }

        _snprintf_s(instanceProperties->runtimeName, sizeof(instanceProperties->runtimeName), _TRUNCATE, "NewLink");

        // This cannot be all 0.
        instanceProperties->runtimeVersion = XR_MAKE_VERSION(
            RuntimeVersionMajor,
            RuntimeVersionMinor,
            (RuntimeVersionMajor == 0 && RuntimeVersionMinor == 0 && RuntimeVersionPatch == 0) ? 1
                                                                                               : RuntimeVersionPatch);

        return XR_SUCCESS;
    }

    // https://www.khronos.org/registry/OpenXR/specs/1.0/html/xrspec.html#xrPollEvent
    XrResult OpenXrRuntime::xrPollEvent(XrInstance instance, XrEventDataBuffer* eventData) {
        if (!m_instanceCreated || instance != (XrInstance)1) {
            return XR_ERROR_HANDLE_INVALID;
        }

        // Generate session events.
        updateSessionState();
        std::unique_lock lock(m_sessionStateMutex);
        if (!m_sessionEventQueue.empty()) {
            XrEventDataSessionStateChanged* const buffer = reinterpret_cast<XrEventDataSessionStateChanged*>(eventData);
            buffer->type = XR_TYPE_EVENT_DATA_SESSION_STATE_CHANGED;
            buffer->next = nullptr;
            buffer->session = (XrSession)1;
            buffer->state = m_sessionEventQueue.front().first;
            buffer->time = m_sessionEventQueue.front().second;
            m_sessionEventQueue.pop_front();

            TraceLoggingWrite(g_traceProvider,
                              "xrPollEvent",
                              TLArg("SessionStateChanged", "Type"),
                              TLArg(xr::ToCString(buffer->state), "State"),
                              TLArg(buffer->time, "Time"));

            return XR_SUCCESS;
        }

        if (m_currentInteractionProfileDirty) {
            XrEventDataInteractionProfileChanged* const buffer =
                reinterpret_cast<XrEventDataInteractionProfileChanged*>(eventData);
            buffer->type = XR_TYPE_EVENT_DATA_INTERACTION_PROFILE_CHANGED;
            buffer->next = nullptr;
            buffer->session = (XrSession)1;
            m_currentInteractionProfileDirty = false;

            return XR_SUCCESS;
        }

        // NewLink: the user recentered (see xrWaitFrame). The new origin is not known yet (it is taken at the next
        // locate), so no pose is given.
        // shortcut: told for LOCAL only; LOCAL_FLOOR and STAGE move with it, add their events if a game needs them.
        if (m_recenterEventPending.exchange(false)) {
            XrEventDataReferenceSpaceChangePending* const buffer =
                reinterpret_cast<XrEventDataReferenceSpaceChangePending*>(eventData);
            *buffer = {XR_TYPE_EVENT_DATA_REFERENCE_SPACE_CHANGE_PENDING};
            buffer->session = (XrSession)1;
            buffer->referenceSpaceType = XR_REFERENCE_SPACE_TYPE_LOCAL;
            buffer->changeTime = nowXrTime();
            buffer->poseValid = XR_FALSE;
            buffer->poseInPreviousSpace.orientation.w = 1;
            return XR_SUCCESS;
        }

        return XR_EVENT_UNAVAILABLE;
    }

    // https://www.khronos.org/registry/OpenXR/specs/1.0/html/xrspec.html#xrResultToString
    XrResult OpenXrRuntime::xrResultToString(XrInstance instance,
                                             XrResult value,
                                             char buffer[XR_MAX_RESULT_STRING_SIZE]) {
#define EMIT_RESULT_STRING(name, value)                                                                                \
    case name:                                                                                                         \
        _snprintf_s(buffer, XR_MAX_RESULT_STRING_SIZE, _TRUNCATE, "%s", #name);                                        \
        break;

        switch (value) {
            XR_LIST_ENUM_XrResult(EMIT_RESULT_STRING);

        default:
            if (XR_FAILED(value)) {
                _snprintf_s(buffer, XR_MAX_RESULT_STRING_SIZE, _TRUNCATE, "XR_UNKNOWN_FAILURE_%d", (int)value);
            } else {
                _snprintf_s(buffer, XR_MAX_RESULT_STRING_SIZE, _TRUNCATE, "XR_UNKNOWN_SUCCESS_%d", (int)value);
            }
        }

#undef EMIT_RESULT_STRING

        return XR_SUCCESS;
    }

    // https://www.khronos.org/registry/OpenXR/specs/1.0/html/xrspec.html#xrStructureTypeToString
    XrResult OpenXrRuntime::xrStructureTypeToString(XrInstance instance,
                                                    XrStructureType value,
                                                    char buffer[XR_MAX_STRUCTURE_NAME_SIZE]) {
#define EMIT_STRUCTURE_TYPE_STRING(name, value)                                                                        \
    case name:                                                                                                         \
        _snprintf_s(buffer, XR_MAX_STRUCTURE_NAME_SIZE, _TRUNCATE, "%s", #name);                                       \
        break;

        switch ((int)value) {
            XR_LIST_ENUM_XrStructureType(EMIT_STRUCTURE_TYPE_STRING);

        default:
            _snprintf_s(buffer, XR_MAX_STRUCTURE_NAME_SIZE, _TRUNCATE, "XR_UNKNOWN_STRUCTURE_TYPE_%d", (int)value);
        }

#undef EMIT_STRUCTURE_TYPE_STRING

        return XR_SUCCESS;
    }

    // https://registry.khronos.org/OpenXR/specs/1.0/html/xrspec.html#XR_KHR_win32_convert_performance_counter_time
    XrResult OpenXrRuntime::xrConvertWin32PerformanceCounterToTimeKHR(XrInstance instance,
                                                                      const LARGE_INTEGER* performanceCounter,
                                                                      XrTime* time) {
        if (!has_XR_KHR_win32_convert_performance_counter_time) {
            return XR_ERROR_FUNCTION_UNSUPPORTED;
        }
        if (!m_instanceCreated || instance != (XrInstance)1) {
            return XR_ERROR_HANDLE_INVALID;
        }
        if (performanceCounter->QuadPart <= 0) {
            return XR_ERROR_TIME_INVALID;
        }

        // NewLink: XrTime is the performance counter in nanoseconds.
        const int64_t c = performanceCounter->QuadPart, f = m_qpcFrequency.QuadPart;
        *time = (c / f) * 1'000'000'000 + (c % f) * 1'000'000'000 / f;

        return XR_SUCCESS;
    }

    XrResult OpenXrRuntime::xrConvertTimeToWin32PerformanceCounterKHR(XrInstance instance,
                                                                      XrTime time,
                                                                      LARGE_INTEGER* performanceCounter) {
        if (!has_XR_KHR_win32_convert_performance_counter_time) {
            return XR_ERROR_FUNCTION_UNSUPPORTED;
        }
        if (!m_instanceCreated || instance != (XrInstance)1) {
            return XR_ERROR_HANDLE_INVALID;
        }
        if (time <= 0) {
            return XR_ERROR_TIME_INVALID;
        }

        const int64_t f = m_qpcFrequency.QuadPart;
        performanceCounter->QuadPart = (time / 1'000'000'000) * f + (time % 1'000'000'000) * f / 1'000'000'000;

        return XR_SUCCESS;
    }

    // https://registry.khronos.org/OpenXR/specs/1.0/html/xrspec.html#XR_KHR_convert_timespec_time
    XrResult OpenXrRuntime::xrConvertTimespecTimeToTimeKHR(XrInstance instance,
                                                           const struct timespec* timespecTime,
                                                           XrTime* time) {
        if (!has_XR_KHR_convert_timespec_time) {
            return XR_ERROR_FUNCTION_UNSUPPORTED;
        }
        if (!m_instanceCreated || instance != (XrInstance)1) {
            return XR_ERROR_HANDLE_INVALID;
        }
        if (timespecTime->tv_sec < 0 || timespecTime->tv_nsec < 0) {
            return XR_ERROR_TIME_INVALID;
        }

        // NewLink: offset between the timespec clock (TIME_UTC) and ours, measured now.
        timespec now{};
        timespec_get(&now, TIME_UTC);
        const int64_t nowTs = (int64_t)now.tv_sec * 1'000'000'000 + now.tv_nsec;
        const int64_t ts = (int64_t)timespecTime->tv_sec * 1'000'000'000 + timespecTime->tv_nsec;
        *time = nowXrTime() + (ts - nowTs);

        return XR_SUCCESS;
    }

    XrResult OpenXrRuntime::xrConvertTimeToTimespecTimeKHR(XrInstance instance,
                                                           XrTime time,
                                                           struct timespec* timespecTime) {
        if (!has_XR_KHR_convert_timespec_time) {
            return XR_ERROR_FUNCTION_UNSUPPORTED;
        }
        if (!m_instanceCreated || instance != (XrInstance)1) {
            return XR_ERROR_HANDLE_INVALID;
        }
        if (time <= 0) {
            return XR_ERROR_TIME_INVALID;
        }

        timespec now{};
        timespec_get(&now, TIME_UTC);
        const int64_t ts = (int64_t)now.tv_sec * 1'000'000'000 + now.tv_nsec + (time - nowXrTime());
        timespecTime->tv_sec = ts / 1'000'000'000;
        timespecTime->tv_nsec = (long)(ts % 1'000'000'000);

        return XR_SUCCESS;
    }

    void OpenXrRuntime::initializeExtensionsTable() {
        m_extensionsTable.push_back( // Direct3D 11 support.
            {XR_KHR_D3D11_ENABLE_EXTENSION_NAME, XR_KHR_D3D11_enable_SPEC_VERSION});
        m_extensionsTable.push_back( // Direct3D 12 support.
            {XR_KHR_D3D12_ENABLE_EXTENSION_NAME, XR_KHR_D3D12_enable_SPEC_VERSION});
        m_extensionsTable.push_back( // Vulkan support.
            {XR_KHR_VULKAN_ENABLE_EXTENSION_NAME, XR_KHR_vulkan_enable_SPEC_VERSION});
        m_extensionsTable.push_back( // Vulkan support.
            {XR_KHR_VULKAN_ENABLE2_EXTENSION_NAME, XR_KHR_vulkan_enable2_SPEC_VERSION});
        m_extensionsTable.push_back( // OpenGL support.
            {XR_KHR_OPENGL_ENABLE_EXTENSION_NAME, XR_KHR_opengl_enable_SPEC_VERSION});
        m_extensionsTable.push_back( // Depth buffer submission (accepted, not used).
            {XR_KHR_COMPOSITION_LAYER_DEPTH_EXTENSION_NAME, XR_KHR_composition_layer_depth_SPEC_VERSION});
        m_extensionsTable.push_back( // Qpc timestamp conversion.
            {XR_KHR_WIN32_CONVERT_PERFORMANCE_COUNTER_TIME_EXTENSION_NAME,
             XR_KHR_win32_convert_performance_counter_time_SPEC_VERSION});
        m_extensionsTable.push_back( // Timespec timestamp conversion.
            {XR_KHR_CONVERT_TIMESPEC_TIME_EXTENSION_NAME, XR_KHR_convert_timespec_time_SPEC_VERSION});
        m_extensionsTable.push_back( // Unreal Engine 5 needs this.
            {XR_EXT_ACTIVE_ACTION_SET_PRIORITY_EXTENSION_NAME, XR_EXT_active_action_set_priority_SPEC_VERSION});

        // Promoted in OpenXR 1.1, exposed in OpenXR 1.0 for good measure.
        m_extensionsTable.push_back({XR_KHR_LOCATE_SPACES_EXTENSION_NAME, XR_KHR_locate_spaces_SPEC_VERSION});
        m_extensionsTable.push_back({XR_KHR_MAINTENANCE1_EXTENSION_NAME, XR_KHR_maintenance1_SPEC_VERSION});
        m_extensionsTable.push_back({XR_EXT_LOCAL_FLOOR_EXTENSION_NAME, XR_EXT_local_floor_SPEC_VERSION});

        m_extensionsTable.push_back({XR_EXT_HAND_TRACKING_EXTENSION_NAME, XR_EXT_hand_tracking_SPEC_VERSION});
        m_extensionsTable.push_back(
            {XR_EXT_EYE_GAZE_INTERACTION_EXTENSION_NAME, XR_EXT_eye_gaze_interaction_SPEC_VERSION});
        m_extensionsTable.push_back(
            {XR_FB_DISPLAY_REFRESH_RATE_EXTENSION_NAME, XR_FB_display_refresh_rate_SPEC_VERSION});
        m_extensionsTable.push_back( // Always empty: MSFS 2024 and other games require it.
            {XR_KHR_VISIBILITY_MASK_EXTENSION_NAME, XR_KHR_visibility_mask_SPEC_VERSION});

        // FIXME: Add new extensions here.
    }

    XrTime OpenXrRuntime::nowXrTime() const {
        LARGE_INTEGER now;
        QueryPerformanceCounter(&now);
        const int64_t c = now.QuadPart, f = m_qpcFrequency.QuadPart;
        return (c / f) * 1'000'000'000 + (c % f) * 1'000'000'000 / f;
    }

    // Singleton class instance.
    std::unique_ptr<OpenXrRuntime> g_instance = nullptr;

    OpenXrApi* GetInstance() {
        if (!g_instance) {
            g_instance = std::make_unique<OpenXrRuntime>();
        }
        return g_instance.get();
    }

    void ResetInstance() {
        g_instance.reset();
    }

} // namespace newlink_openxr

extern "C" __declspec(dllexport) const char* WINAPI getVersionString() {
    return newlink_openxr::RuntimePrettyName.c_str();
}

BOOL APIENTRY DllMain(HMODULE hModule, DWORD ul_reason_for_call, LPVOID lpReserved) {
    switch (ul_reason_for_call) {
    case DLL_PROCESS_ATTACH:
        TraceLoggingRegister(newlink_openxr::log::g_traceProvider);
        newlink_openxr::utils::InitializeHighPrecisionTimer();
        break;

    case DLL_PROCESS_DETACH:
        TraceLoggingUnregister(newlink_openxr::log::g_traceProvider);
        break;

    case DLL_THREAD_ATTACH:
    case DLL_THREAD_DETACH:
        break;
    }
    return TRUE;
}
