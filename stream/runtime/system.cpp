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

namespace newlink_openxr {

    using namespace newlink_openxr::log;
    using namespace newlink_openxr::utils;
    using namespace xr::math;

    // https://www.khronos.org/registry/OpenXR/specs/1.0/html/xrspec.html#xrGetSystem
    XrResult OpenXrRuntime::xrGetSystem(XrInstance instance, const XrSystemGetInfo* getInfo, XrSystemId* systemId) {
        if (getInfo->type != XR_TYPE_SYSTEM_GET_INFO) {
            return XR_ERROR_VALIDATION_FAILURE;
        }

        TraceLoggingWrite(g_traceProvider,
                          "xrGetSystem",
                          TLXArg(instance, "Instance"),
                          TLArg(xr::ToCString(getInfo->formFactor), "FormFactor"));

        if (!m_instanceCreated || instance != (XrInstance)1) {
            return XR_ERROR_HANDLE_INVALID;
        }

        if (getInfo->formFactor != XR_FORM_FACTOR_HEAD_MOUNTED_DISPLAY) {
            return XR_ERROR_FORM_FACTOR_UNSUPPORTED;
        }

        // NewLink: the system exists while the NewLink server runs with a headset connected.
        if (!ensureServer()) {
            return XR_ERROR_FORM_FACTOR_UNAVAILABLE;
        }

        m_systemCreated = true;
        *systemId = (XrSystemId)1;

        return XR_SUCCESS;
    }

    // https://www.khronos.org/registry/OpenXR/specs/1.0/html/xrspec.html#xrGetSystemProperties
    XrResult OpenXrRuntime::xrGetSystemProperties(XrInstance instance,
                                                  XrSystemId systemId,
                                                  XrSystemProperties* properties) {
        if (properties->type != XR_TYPE_SYSTEM_PROPERTIES) {
            return XR_ERROR_VALIDATION_FAILURE;
        }

        if (!m_instanceCreated || instance != (XrInstance)1) {
            return XR_ERROR_HANDLE_INVALID;
        }

        if (!m_systemCreated || systemId != (XrSystemId)1) {
            return XR_ERROR_SYSTEM_INVALID;
        }

        properties->vendorId = 0;
        _snprintf_s(properties->systemName,
                    sizeof(properties->systemName),
                    _TRUNCATE,
                    "NewLink (%.32s)",
                    m_headset.info.name);
        properties->systemId = systemId;
        properties->trackingProperties.positionTracking = XR_TRUE;
        properties->trackingProperties.orientationTracking = XR_TRUE;

        // NewLink: hands and eye gaze come from the headset when it has them (the headset app reports neither in
        // HeadsetInfo yet, so they are announced and stay inactive on headsets without them).
        for (auto entry = reinterpret_cast<XrBaseOutStructure*>(properties->next); entry; entry = entry->next) {
            if (has_XR_EXT_hand_tracking && entry->type == XR_TYPE_SYSTEM_HAND_TRACKING_PROPERTIES_EXT) {
                reinterpret_cast<XrSystemHandTrackingPropertiesEXT*>(entry)->supportsHandTracking = XR_TRUE;
            } else if (has_XR_EXT_eye_gaze_interaction &&
                       entry->type == XR_TYPE_SYSTEM_EYE_GAZE_INTERACTION_PROPERTIES_EXT) {
                reinterpret_cast<XrSystemEyeGazeInteractionPropertiesEXT*>(entry)->supportsEyeGazeInteraction = XR_TRUE;
            }
        }

        // NewLink: projection and quad layers are composed on the PC (compositor.cpp).
        properties->graphicsProperties.maxLayerCount = XR_MIN_COMPOSITION_LAYERS_SUPPORTED;
        properties->graphicsProperties.maxSwapchainImageWidth = 16384;
        properties->graphicsProperties.maxSwapchainImageHeight = 16384;

        return XR_SUCCESS;
    }

    // https://www.khronos.org/registry/OpenXR/specs/1.0/html/xrspec.html#xrEnumerateEnvironmentBlendModes
    XrResult OpenXrRuntime::xrEnumerateEnvironmentBlendModes(XrInstance instance,
                                                             XrSystemId systemId,
                                                             XrViewConfigurationType viewConfigurationType,
                                                             uint32_t environmentBlendModeCapacityInput,
                                                             uint32_t* environmentBlendModeCountOutput,
                                                             XrEnvironmentBlendMode* environmentBlendModes) {
        // We only support immersive VR mode.
        static const XrEnvironmentBlendMode blendModes[] = {XR_ENVIRONMENT_BLEND_MODE_OPAQUE};

        if (!m_instanceCreated || instance != (XrInstance)1) {
            return XR_ERROR_HANDLE_INVALID;
        }

        if (!m_systemCreated || systemId != (XrSystemId)1) {
            return XR_ERROR_SYSTEM_INVALID;
        }

        if (viewConfigurationType != XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO) {
            if (viewConfigurationType == XR_VIEW_CONFIGURATION_TYPE_PRIMARY_MONO ||
                (m_apiMinor >= 1 &&
                 viewConfigurationType == XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO_WITH_FOVEATED_INSET)) {
                return XR_ERROR_VIEW_CONFIGURATION_TYPE_UNSUPPORTED;
            }
            return XR_ERROR_VALIDATION_FAILURE;
        }

        if (environmentBlendModeCapacityInput && environmentBlendModeCapacityInput < ARRAYSIZE(blendModes)) {
            return XR_ERROR_SIZE_INSUFFICIENT;
        }

        *environmentBlendModeCountOutput = ARRAYSIZE(blendModes);
        if (environmentBlendModeCapacityInput && environmentBlendModes) {
            for (uint32_t i = 0; i < *environmentBlendModeCountOutput; i++) {
                environmentBlendModes[i] = blendModes[i];
            }
        }

        return XR_SUCCESS;
    }

    // NewLink: replaces ensureOVRSession(). Connects to the NewLink server and caches the headset's description. The
    // description is latched for the lifetime of the system (OpenXR does not let it change).
    bool OpenXrRuntime::ensureServer() {
        if (!m_server.Open()) {
            OnceLog("The NewLink server is not running\n");
            return false;
        }

        nlr::Headset headset{};
        if (!m_server.GetHeadset(&headset)) {
            OnceLog("No headset is connected to the NewLink server\n");
            return false;
        }

        if (m_systemCreated) {
            return true;
        }

        m_headset = headset;
        m_adapterLuid = headset.adapter;
        m_displayRefreshRate = headset.info.refresh_hz > 20 ? headset.info.refresh_hz : 90.f;
        for (uint32_t i = 0; i < xr::StereoView::Count; i++) {
            m_cachedEyeFov[i].angleLeft = headset.info.fov[i][0];
            m_cachedEyeFov[i].angleRight = headset.info.fov[i][1];
            m_cachedEyeFov[i].angleUp = headset.info.fov[i][2];
            m_cachedEyeFov[i].angleDown = headset.info.fov[i][3];
            // shortcut: the eyes keep the head's orientation (HeadsetInfo has no eye rotation); upgrade if a headset
            // with canted displays is supported.
            m_cachedEyeOffset[i] = Pose::Translation(
                {headset.info.eye_offset[i][0], headset.info.eye_offset[i][1], headset.info.eye_offset[i][2]});
        }

        Log("Device is: %.32s, %.0f Hz, %ux%u per eye\n",
            headset.info.name,
            m_displayRefreshRate,
            headset.width,
            headset.height);
        for (uint32_t i = 0; i < xr::StereoView::Count; i++) {
            Log("  FOV %u: (l:%.3f, r:%.3f, u:%.3f, d:%.3f)\n",
                i,
                m_cachedEyeFov[i].angleLeft,
                m_cachedEyeFov[i].angleRight,
                m_cachedEyeFov[i].angleUp,
                m_cachedEyeFov[i].angleDown);
        }

        return true;
    }

} // namespace newlink_openxr
