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

    // https://www.khronos.org/registry/OpenXR/specs/1.0/html/xrspec.html#xrCreateSession
    XrResult OpenXrRuntime::xrCreateSession(XrInstance instance,
                                            const XrSessionCreateInfo* createInfo,
                                            XrSession* session) {
        if (createInfo->type != XR_TYPE_SESSION_CREATE_INFO) {
            return XR_ERROR_VALIDATION_FAILURE;
        }

        TraceLoggingWrite(g_traceProvider, "xrCreateSession", TLXArg(instance, "Instance"));

        if (!m_instanceCreated || instance != (XrInstance)1) {
            return XR_ERROR_HANDLE_INVALID;
        }

        if (!m_systemCreated || createInfo->systemId != (XrSystemId)1) {
            return XR_ERROR_SYSTEM_INVALID;
        }

        // We only support one concurrent session.
        if (m_sessionCreated) {
            return XR_ERROR_LIMIT_REACHED;
        }

        // Get the graphics device and initialize the necessary resources.
        bool hasGraphicsBindings = false;
        const XrBaseInStructure* entry = reinterpret_cast<const XrBaseInStructure*>(createInfo->next);
        while (entry && !hasGraphicsBindings) {
            XrResult result = XR_SUCCESS;
            const bool known =
                (has_XR_KHR_D3D11_enable && entry->type == XR_TYPE_GRAPHICS_BINDING_D3D11_KHR) ||
                (has_XR_KHR_D3D12_enable && entry->type == XR_TYPE_GRAPHICS_BINDING_D3D12_KHR) ||
                ((has_XR_KHR_vulkan_enable || has_XR_KHR_vulkan_enable2) &&
                 entry->type == XR_TYPE_GRAPHICS_BINDING_VULKAN_KHR) ||
                (has_XR_KHR_opengl_enable && entry->type == XR_TYPE_GRAPHICS_BINDING_OPENGL_WIN32_KHR);
            if (known && !m_graphicsRequirementQueried) {
                return XR_ERROR_GRAPHICS_REQUIREMENTS_CALL_MISSING;
            }

            if (has_XR_KHR_D3D11_enable && entry->type == XR_TYPE_GRAPHICS_BINDING_D3D11_KHR) {
                result = initializeD3D11(*reinterpret_cast<const XrGraphicsBindingD3D11KHR*>(entry));
            } else if (has_XR_KHR_D3D12_enable && entry->type == XR_TYPE_GRAPHICS_BINDING_D3D12_KHR) {
                result = initializeD3D12(*reinterpret_cast<const XrGraphicsBindingD3D12KHR*>(entry));
            } else if ((has_XR_KHR_vulkan_enable || has_XR_KHR_vulkan_enable2) &&
                       entry->type == XR_TYPE_GRAPHICS_BINDING_VULKAN_KHR) {
                result = initializeVulkan(*reinterpret_cast<const XrGraphicsBindingVulkanKHR*>(entry));
            } else if (has_XR_KHR_opengl_enable && entry->type == XR_TYPE_GRAPHICS_BINDING_OPENGL_WIN32_KHR) {
                result = initializeOpenGL(*reinterpret_cast<const XrGraphicsBindingOpenGLWin32KHR*>(entry));
            }
            if (XR_FAILED(result)) {
                cleanupGraphics();
                return result;
            }
            hasGraphicsBindings = known;
            entry = entry->next;
        }

        // NewLink: no headless sessions (nothing to stream).
        if (!hasGraphicsBindings) {
            Log("No supported graphics binding (Direct3D 11 or 12, Vulkan, OpenGL)\n");
            return XR_ERROR_GRAPHICS_DEVICE_INVALID;
        }

        // This should never happen if the app is properly polling xrGetSystem(). But there is still a tiny race
        // condition window even if it does.
        if (!ensureServer()) {
            cleanupGraphics();
            return XR_ERROR_INITIALIZATION_FAILED;
        }

        // FIXME: Reset the session and frame state here.
        m_frameWaited = m_frameBegun = m_frameCompleted = 0;
        startGpuWatch();
        m_sessionCreated = true;
        m_submittedFrames = m_droppedFrames = 0;
        m_sessionState = XR_SESSION_STATE_IDLE;
        updateSessionState(true);

        m_isControllerActive[xr::Side::Left] = m_isControllerActive[xr::Side::Right] = false;
        m_cachedControllerType[0].clear();
        m_cachedControllerType[1].clear();
        m_currentInteractionProfile[xr::Side::Left] = m_currentInteractionProfile[xr::Side::Right] = XR_NULL_PATH;
        rebindControllerActions(xr::Side::Left);
        rebindControllerActions(xr::Side::Right);
        m_attachedActionSets.clear();
        m_activeActionSets.clear();

        // NewLink: the origin is the headset's stage space (floor level).
        m_originSpace = new Space;
        m_originSpace->referenceType = XR_REFERENCE_SPACE_TYPE_STAGE;   // the headset's stage (space.cpp)
        m_originSpace->poseInSpace = Pose::Identity();

        m_viewSpace = new Space;
        m_viewSpace->referenceType = XR_REFERENCE_SPACE_TYPE_VIEW;
        m_viewSpace->poseInSpace = Pose::Identity();

        *session = (XrSession)1;

        return XR_SUCCESS;
    }

    // The application's API first (it flushes its queue), then the runtime's own device.
    void OpenXrRuntime::cleanupGraphics() {
        stopGpuWatch();
        cleanupD3D12();
        cleanupVulkan();
        cleanupOpenGL();
        cleanupD3D11();
        cleanupSubmissionDevice();
    }

    // https://www.khronos.org/registry/OpenXR/specs/1.0/html/xrspec.html#xrDestroySession
    XrResult OpenXrRuntime::xrDestroySession(XrSession session) {
        TraceLoggingWrite(g_traceProvider, "xrDestroySession", TLXArg(session, "Session"));

        if (!m_sessionCreated || session != (XrSession)1) {
            return XR_ERROR_HANDLE_INVALID;
        }

        // Destroy action spaces (tied to session).
        for (auto space : m_spaces) {
            Space* xrSpace = (Space*)space;
            delete xrSpace;
        }
        m_spaces.clear();
        delete m_originSpace;
        delete m_viewSpace;
        m_originSpace = m_viewSpace = nullptr;

        // Destroy all swapchains (tied to session).
        while (m_swapchains.size()) {
            // TODO: Ideally we do not invoke OpenXR public APIs to avoid confusing event tracing and possible
            // deadlocks.
            CHECK_XRCMD(xrDestroySwapchain(*m_swapchains.begin()));
        }

        // We do not destroy actionsets and actions, since they are tied to the instance.
        for (auto tracker : m_handTrackers) {
            delete (HandTracker*)tracker;
        }
        m_handTrackers.clear();
        m_wantedTracking &= ~(uint32_t)nlp::kTrackHands;
        m_server.WantTracking(m_wantedTracking);

        Log("Session ended: %llu frames sent, %llu dropped\n", m_submittedFrames, m_droppedFrames);
        m_server.ReleaseTextures();
        cleanupGraphics();

        m_sessionState = XR_SESSION_STATE_UNKNOWN;
        m_sessionCreated = false;
        m_sessionBegun = false;
        m_sessionLossPending = false;
        m_sessionStopping = false;
        m_sessionExiting = false;

        return XR_SUCCESS;
    }

    // https://www.khronos.org/registry/OpenXR/specs/1.0/html/xrspec.html#xrBeginSession
    XrResult OpenXrRuntime::xrBeginSession(XrSession session, const XrSessionBeginInfo* beginInfo) {
        if (beginInfo->type != XR_TYPE_SESSION_BEGIN_INFO) {
            return XR_ERROR_VALIDATION_FAILURE;
        }

        if (!m_sessionCreated || session != (XrSession)1) {
            return XR_ERROR_HANDLE_INVALID;
        }

        if (beginInfo->primaryViewConfigurationType != XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO) {
            if (beginInfo->primaryViewConfigurationType == XR_VIEW_CONFIGURATION_TYPE_PRIMARY_MONO ||
                (m_apiMinor >= 1 && beginInfo->primaryViewConfigurationType ==
                                        XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO_WITH_FOVEATED_INSET)) {
                return XR_ERROR_VIEW_CONFIGURATION_TYPE_UNSUPPORTED;
            }
            return XR_ERROR_VALIDATION_FAILURE;
        }

        if (m_sessionBegun) {
            return XR_ERROR_SESSION_RUNNING;
        }

        if (m_sessionState != XR_SESSION_STATE_READY) {
            return XR_ERROR_SESSION_NOT_READY;
        }

        m_sessionBegun = true;
        updateSessionState();

        return XR_SUCCESS;
    }

    // https://www.khronos.org/registry/OpenXR/specs/1.0/html/xrspec.html#xrEndSession
    XrResult OpenXrRuntime::xrEndSession(XrSession session) {
        if (!m_sessionCreated || session != (XrSession)1) {
            return XR_ERROR_HANDLE_INVALID;
        }

        if (!m_sessionBegun) {
            return XR_ERROR_SESSION_NOT_RUNNING;
        }

        if (m_sessionState != XR_SESSION_STATE_STOPPING) {
            return XR_ERROR_SESSION_NOT_STOPPING;
        }

        m_sessionExiting = true;
        updateSessionState();

        return XR_SUCCESS;
    }

    // https://www.khronos.org/registry/OpenXR/specs/1.0/html/xrspec.html#xrRequestExitSession
    XrResult OpenXrRuntime::xrRequestExitSession(XrSession session) {
        if (!m_sessionCreated || session != (XrSession)1) {
            return XR_ERROR_HANDLE_INVALID;
        }

        if (!m_sessionBegun || m_sessionState == XR_SESSION_STATE_IDLE || m_sessionState == XR_SESSION_STATE_EXITING) {
            return XR_ERROR_SESSION_NOT_RUNNING;
        }

        m_sessionStopping = true;
        updateSessionState();

        return XR_SUCCESS;
    }

    // https://www.khronos.org/registry/OpenXR/specs/1.0/html/xrspec.html#xrGetVisibilityMaskKHR
    XrResult OpenXrRuntime::xrGetVisibilityMaskKHR(XrSession session,
                                                   XrViewConfigurationType viewConfigurationType,
                                                   uint32_t viewIndex,
                                                   XrVisibilityMaskTypeKHR visibilityMaskType,
                                                   XrVisibilityMaskKHR* visibilityMask) {
        if (visibilityMask->type != XR_TYPE_VISIBILITY_MASK_KHR) {
            return XR_ERROR_VALIDATION_FAILURE;
        }

        TraceLoggingWrite(g_traceProvider,
                          "xrGetVisibilityMaskKHR",
                          TLXArg(session, "Session"),
                          TLArg(xr::ToCString(viewConfigurationType), "ViewConfigurationType"),
                          TLArg(viewIndex, "ViewIndex"),
                          TLArg(xr::ToCString(visibilityMaskType), "VisibilityMaskType"));

        if (!has_XR_KHR_visibility_mask) {
            return XR_ERROR_FUNCTION_UNSUPPORTED;
        }

        if (!m_sessionCreated || session != (XrSession)1) {
            return XR_ERROR_HANDLE_INVALID;
        }

        if (viewConfigurationType != XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO) {
            if (viewConfigurationType == XR_VIEW_CONFIGURATION_TYPE_PRIMARY_MONO ||
                (m_apiMinor >= 1 &&
                 viewConfigurationType == XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO_WITH_FOVEATED_INSET)) {
                return XR_ERROR_VIEW_CONFIGURATION_TYPE_UNSUPPORTED;
            }
            return XR_ERROR_VALIDATION_FAILURE;
        }

        if (viewIndex >= xr::StereoView::Count) {
            return XR_ERROR_VALIDATION_FAILURE;
        }

        if (visibilityMaskType != XR_VISIBILITY_MASK_TYPE_HIDDEN_TRIANGLE_MESH_KHR &&
            visibilityMaskType != XR_VISIBILITY_MASK_TYPE_VISIBLE_TRIANGLE_MESH_KHR &&
            visibilityMaskType != XR_VISIBILITY_MASK_TYPE_LINE_LOOP_KHR) {
            return XR_ERROR_VALIDATION_FAILURE;
        }

        // Always empty ("no mask"): the headset does not send its lens mask.
        visibilityMask->vertexCountOutput = 0;
        visibilityMask->indexCountOutput = 0;

        return XR_SUCCESS;
    }

    // Update the session state machine.
    // NewLink: visible and focused while the headset is connected (LibOVR's IsVisible and HmdMounted before).
    void OpenXrRuntime::updateSessionState(bool forceSendEvent) {
        std::unique_lock lock(m_sessionStateMutex);
        if (forceSendEvent) {
            m_sessionEventQueue.push_back(std::make_pair(m_sessionState, nowXrTime()));
        }

        while (true) {
            const auto oldSessionState = m_sessionState;
            switch (m_sessionState) {
            case XR_SESSION_STATE_IDLE:
                if (m_sessionExiting) {
                    m_sessionState = XR_SESSION_STATE_EXITING;
                } else {
                    m_sessionState = XR_SESSION_STATE_READY;
                }
                break;
            case XR_SESSION_STATE_READY:
                if (m_frameCompleted > 0) {
                    m_sessionState = XR_SESSION_STATE_SYNCHRONIZED;
                }
                break;
            case XR_SESSION_STATE_SYNCHRONIZED:
                if (m_sessionStopping) {
                    m_sessionState = XR_SESSION_STATE_STOPPING;
                } else if (m_isVisible) {
                    m_sessionState = XR_SESSION_STATE_VISIBLE;
                }
                break;
            case XR_SESSION_STATE_VISIBLE:
                if (m_sessionStopping || !m_isVisible) {
                    m_sessionState = XR_SESSION_STATE_SYNCHRONIZED;
                } else {
                    m_sessionState = XR_SESSION_STATE_FOCUSED;
                }
                break;
            case XR_SESSION_STATE_FOCUSED:
                if (m_sessionStopping || !m_isVisible) {
                    m_sessionState = XR_SESSION_STATE_VISIBLE;
                }
                break;
            case XR_SESSION_STATE_STOPPING:
                if (m_sessionExiting) {
                    m_sessionState = XR_SESSION_STATE_IDLE;
                }
                break;
            }

            if (m_sessionState != oldSessionState) {
                m_sessionEventQueue.push_back(std::make_pair(m_sessionState, nowXrTime()));
            } else {
                break;
            }
        }
    }

} // namespace newlink_openxr
