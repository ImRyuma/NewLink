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

    // https://www.khronos.org/registry/OpenXR/specs/1.0/html/xrspec.html#xrEnumerateReferenceSpaces
    XrResult OpenXrRuntime::xrEnumerateReferenceSpaces(XrSession session,
                                                       uint32_t spaceCapacityInput,
                                                       uint32_t* spaceCountOutput,
                                                       XrReferenceSpaceType* spaces) {
        std::vector<XrReferenceSpaceType> referenceSpaces;
        referenceSpaces.push_back(XR_REFERENCE_SPACE_TYPE_VIEW);
        referenceSpaces.push_back(XR_REFERENCE_SPACE_TYPE_LOCAL);
        referenceSpaces.push_back(XR_REFERENCE_SPACE_TYPE_STAGE);
        if (has_XR_EXT_local_floor || m_apiMinor >= 1) {
            referenceSpaces.push_back(XR_REFERENCE_SPACE_TYPE_LOCAL_FLOOR_EXT);
        }

        if (!m_sessionCreated || session != (XrSession)1) {
            return XR_ERROR_HANDLE_INVALID;
        }

        if (spaceCapacityInput && spaceCapacityInput < referenceSpaces.size()) {
            return XR_ERROR_SIZE_INSUFFICIENT;
        }

        *spaceCountOutput = (uint32_t)referenceSpaces.size();
        if (spaceCapacityInput && spaces) {
            for (uint32_t i = 0; i < *spaceCountOutput; i++) {
                spaces[i] = referenceSpaces[i];
            }
        }

        return XR_SUCCESS;
    }

    // https://www.khronos.org/registry/OpenXR/specs/1.0/html/xrspec.html#xrCreateReferenceSpace
    XrResult OpenXrRuntime::xrCreateReferenceSpace(XrSession session,
                                                   const XrReferenceSpaceCreateInfo* createInfo,
                                                   XrSpace* space) {
        if (createInfo->type != XR_TYPE_REFERENCE_SPACE_CREATE_INFO) {
            return XR_ERROR_VALIDATION_FAILURE;
        }

        if (!m_sessionCreated || session != (XrSession)1) {
            return XR_ERROR_HANDLE_INVALID;
        }

        if (createInfo->referenceSpaceType == XR_REFERENCE_SPACE_TYPE_LOCAL_FLOOR_EXT &&
            !(has_XR_EXT_local_floor || m_apiMinor >= 1)) {
            return XR_ERROR_REFERENCE_SPACE_UNSUPPORTED;
        }

        if (createInfo->referenceSpaceType != XR_REFERENCE_SPACE_TYPE_VIEW &&
            createInfo->referenceSpaceType != XR_REFERENCE_SPACE_TYPE_LOCAL &&
            createInfo->referenceSpaceType != XR_REFERENCE_SPACE_TYPE_STAGE &&
            createInfo->referenceSpaceType != XR_REFERENCE_SPACE_TYPE_LOCAL_FLOOR_EXT) {
            // TODO: This is likely incorrect, but CTS has the wrong error check.
            // Should return XR_ERROR_VALIDATION_FAILURE.
            return XR_ERROR_REFERENCE_SPACE_UNSUPPORTED;
        }

        if (!Quaternion::IsNormalized(createInfo->poseInReferenceSpace.orientation)) {
            return XR_ERROR_POSE_INVALID;
        }

        std::unique_lock lock(m_actionsAndSpacesMutex);

        // Create the internal struct.
        Space& xrSpace = *new Space;
        xrSpace.referenceType = createInfo->referenceSpaceType;
        xrSpace.poseInSpace = createInfo->poseInReferenceSpace;

        *space = (XrSpace)&xrSpace;

        // Maintain a list of known spaces for validation and cleanup.
        m_spaces.insert(*space);

        return XR_SUCCESS;
    }

    // https://www.khronos.org/registry/OpenXR/specs/1.0/html/xrspec.html#xrCreateActionSpace
    XrResult OpenXrRuntime::xrCreateActionSpace(XrSession session,
                                                const XrActionSpaceCreateInfo* createInfo,
                                                XrSpace* space) {
        if (createInfo->type != XR_TYPE_ACTION_SPACE_CREATE_INFO) {
            return XR_ERROR_VALIDATION_FAILURE;
        }

        if (!m_sessionCreated || session != (XrSession)1) {
            return XR_ERROR_HANDLE_INVALID;
        }

        std::unique_lock lock(m_actionsAndSpacesMutex);

        if (createInfo->action != XR_NULL_HANDLE) {
            if (!m_actions.count(createInfo->action)) {
                return XR_ERROR_HANDLE_INVALID;
            }

            Action& xrAction = *(Action*)createInfo->action;
            if (xrAction.type != XR_ACTION_TYPE_POSE_INPUT) {
                return XR_ERROR_ACTION_TYPE_MISMATCH;
            }
        }

        // Create the internal struct.
        Space& xrSpace = *new Space;
        xrSpace.referenceType = XR_REFERENCE_SPACE_TYPE_MAX_ENUM;
        xrSpace.action = createInfo->action;
        xrSpace.subActionPath = createInfo->subactionPath;
        xrSpace.poseInSpace = createInfo->poseInActionSpace;

        *space = (XrSpace)&xrSpace;

        // Maintain a list of known spaces for validation and cleanup.
        m_spaces.insert(*space);

        return XR_SUCCESS;
    }

    // https://www.khronos.org/registry/OpenXR/specs/1.0/html/xrspec.html#xrGetReferenceSpaceBoundsRect
    XrResult OpenXrRuntime::xrGetReferenceSpaceBoundsRect(XrSession session,
                                                          XrReferenceSpaceType referenceSpaceType,
                                                          XrExtent2Df* bounds) {
        if (!m_sessionCreated || session != (XrSession)1) {
            return XR_ERROR_HANDLE_INVALID;
        }

        if (referenceSpaceType == XR_REFERENCE_SPACE_TYPE_LOCAL_FLOOR_EXT &&
            !(has_XR_EXT_local_floor || m_apiMinor >= 1)) {
            return XR_ERROR_REFERENCE_SPACE_UNSUPPORTED;
        }

        if (referenceSpaceType != XR_REFERENCE_SPACE_TYPE_VIEW && referenceSpaceType != XR_REFERENCE_SPACE_TYPE_LOCAL &&
            referenceSpaceType != XR_REFERENCE_SPACE_TYPE_STAGE &&
            referenceSpaceType != XR_REFERENCE_SPACE_TYPE_LOCAL_FLOOR_EXT) {
            // TODO: This is likely incorrect, but CTS has the wrong error check.
            // Should return XR_ERROR_VALIDATION_FAILURE.
            return XR_ERROR_REFERENCE_SPACE_UNSUPPORTED;
        }

        bounds->width = bounds->height = 0.f;
        return XR_SPACE_BOUNDS_UNAVAILABLE;
    }

    // https://www.khronos.org/registry/OpenXR/specs/1.0/html/xrspec.html#xrLocateSpace
    XrResult OpenXrRuntime::xrLocateSpace(XrSpace space, XrSpace baseSpace, XrTime time, XrSpaceLocation* location) {
        if (location->type != XR_TYPE_SPACE_LOCATION) {
            return XR_ERROR_VALIDATION_FAILURE;
        }

        location->locationFlags = 0;

        std::shared_lock lock(m_actionsAndSpacesMutex);

        if (!m_spaces.count(space) || !m_spaces.count(baseSpace)) {
            return XR_ERROR_HANDLE_INVALID;
        }

        if (time <= 0) {
            // Workaround: the OculusXR plugin is passing a time of 0 during initialization.
            if (!m_isOculusXrPlugin) {
                return XR_ERROR_TIME_INVALID;
            }
        }

        XrSpaceVelocity* velocity = reinterpret_cast<XrSpaceVelocity*>(location->next);
        while (velocity) {
            if (velocity->type == XR_TYPE_SPACE_VELOCITY) {
                break;
            }
            velocity = reinterpret_cast<XrSpaceVelocity*>(velocity->next);
        }

        Space& xrSpace = *(Space*)space;
        Space& xrBaseSpace = *(Space*)baseSpace;

        location->locationFlags = locateSpace(xrSpace, xrBaseSpace, time, location->pose, velocity);

        return XR_SUCCESS;
    }

    // https://www.khronos.org/registry/OpenXR/specs/1.1/html/xrspec.html#xrLocateSpacesKHR
    XrResult OpenXrRuntime::xrLocateSpacesKHR(XrSession session,
                                              const XrSpacesLocateInfoKHR* locateInfo,
                                              XrSpaceLocationsKHR* spaceLocations) {
        if (!has_XR_KHR_locate_spaces) {
            return XR_ERROR_FUNCTION_UNSUPPORTED;
        }

        return xrLocateSpacesCommon(session, locateInfo, spaceLocations);
    }

    // https://www.khronos.org/registry/OpenXR/specs/1.1/html/xrspec.html#xrLocateSpacesKHR
    XrResult OpenXrRuntime::xrLocateSpaces(XrSession session,
                                           const XrSpacesLocateInfo* locateInfo,
                                           XrSpaceLocations* spaceLocations) {
        if (m_apiMinor < 1) {
            return XR_ERROR_FUNCTION_UNSUPPORTED;
        }

        return xrLocateSpacesCommon(session, locateInfo, spaceLocations);
    }

    // https://www.khronos.org/registry/OpenXR/specs/1.0/html/xrspec.html#xrLocateViews
    XrResult OpenXrRuntime::xrLocateViews(XrSession session,
                                          const XrViewLocateInfo* viewLocateInfo,
                                          XrViewState* viewState,
                                          uint32_t viewCapacityInput,
                                          uint32_t* viewCountOutput,
                                          XrView* views) {
        if (viewLocateInfo->type != XR_TYPE_VIEW_LOCATE_INFO || viewState->type != XR_TYPE_VIEW_STATE) {
            return XR_ERROR_VALIDATION_FAILURE;
        }

        if (!m_sessionCreated || session != (XrSession)1) {
            return XR_ERROR_HANDLE_INVALID;
        }

        if (viewLocateInfo->displayTime <= 0) {
            // Workaround: the OculusXR plugin is passing a time of 0 during early init and will refuse to submit frames
            // if we error out.
            if (!m_isOculusXrPlugin) {
                return XR_ERROR_TIME_INVALID;
            }
        }

        if (viewLocateInfo->viewConfigurationType != XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO) {
            if (viewLocateInfo->viewConfigurationType == XR_VIEW_CONFIGURATION_TYPE_PRIMARY_MONO ||
                (m_apiMinor >= 1 && viewLocateInfo->viewConfigurationType ==
                                        XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO_WITH_FOVEATED_INSET)) {
                return XR_ERROR_VIEW_CONFIGURATION_TYPE_UNSUPPORTED;
            }
            return XR_ERROR_VALIDATION_FAILURE;
        }

        if (viewCapacityInput && viewCapacityInput < xr::StereoView::Count) {
            return XR_ERROR_SIZE_INSUFFICIENT;
        }

        std::shared_lock lock(m_actionsAndSpacesMutex);

        if (!m_spaces.count(viewLocateInfo->space)) {
            return XR_ERROR_HANDLE_INVALID;
        }

        *viewCountOutput = xr::StereoView::Count;

        if (viewCapacityInput && views) {
            // Get the HMD pose in the base space.
            XrPosef headPose;
            viewState->viewStateFlags =
                locateSpace(*m_viewSpace, *(Space*)viewLocateInfo->space, viewLocateInfo->displayTime, headPose);

            if (viewState->viewStateFlags & (XR_VIEW_STATE_POSITION_VALID_BIT | XR_VIEW_STATE_ORIENTATION_VALID_BIT)) {
                // Calculate poses for each eye.
                for (uint32_t i = 0; i < *viewCountOutput; i++) {
                    if (views[i].type != XR_TYPE_VIEW) {
                        return XR_ERROR_VALIDATION_FAILURE;
                    }

                    views[i].pose = Pose::Multiply(m_cachedEyeOffset[i], headPose);
                    views[i].fov = m_cachedEyeFov[i];
                }
            } else {
                // All or nothing.
                viewState->viewStateFlags = 0;
            }
        }

        return XR_SUCCESS;
    }

    // https://www.khronos.org/registry/OpenXR/specs/1.0/html/xrspec.html#xrDestroySpace
    XrResult OpenXrRuntime::xrDestroySpace(XrSpace space) {
        std::unique_lock lock(m_actionsAndSpacesMutex);

        if (!m_spaces.count(space)) {
            return XR_ERROR_HANDLE_INVALID;
        }

        Space* xrSpace = (Space*)space;
        delete xrSpace;
        m_spaces.erase(space);

        return XR_SUCCESS;
    }

    XrResult OpenXrRuntime::xrLocateSpacesCommon(XrSession session,
                                                 const XrSpacesLocateInfoKHR* locateInfo,
                                                 XrSpaceLocationsKHR* spaceLocations) {
        if (locateInfo->type != XR_TYPE_SPACES_LOCATE_INFO_KHR || spaceLocations->type != XR_TYPE_SPACE_LOCATIONS_KHR) {
            return XR_ERROR_VALIDATION_FAILURE;
        }

        if (locateInfo->spaceCount == 0 || locateInfo->spaceCount != spaceLocations->locationCount) {
            return XR_ERROR_VALIDATION_FAILURE;
        }

        if (!m_sessionCreated || session != (XrSession)1) {
            return XR_ERROR_HANDLE_INVALID;
        }

        // TODO: This could perhaps be optimized.
        XrSpaceVelocitiesKHR* velocities = reinterpret_cast<XrSpaceVelocitiesKHR*>(spaceLocations->next);
        while (velocities) {
            if (velocities->type == XR_TYPE_SPACE_VELOCITIES_KHR) {
                break;
            }
            velocities = reinterpret_cast<XrSpaceVelocitiesKHR*>(velocities->next);
        }

        if (velocities && locateInfo->spaceCount != velocities->velocityCount) {
            return XR_ERROR_VALIDATION_FAILURE;
        }

        for (uint32_t i = 0; i < locateInfo->spaceCount; i++) {
            XrSpaceLocation location{XR_TYPE_SPACE_LOCATION};
            XrSpaceVelocity velocity{XR_TYPE_SPACE_VELOCITY};
            if (velocities) {
                location.next = &velocity;
            }
            const auto result =
                xrLocateSpace(locateInfo->spaces[i], locateInfo->baseSpace, locateInfo->time, &location);
            if (XR_SUCCEEDED(result)) {
                spaceLocations->locations[i].locationFlags = location.locationFlags;
                spaceLocations->locations[i].pose = location.pose;
                if (velocities) {
                    velocities->velocities[i].velocityFlags = velocity.velocityFlags;
                    velocities->velocities[i].angularVelocity = velocity.angularVelocity;
                    velocities->velocities[i].linearVelocity = velocity.linearVelocity;
                }
            } else {
                return result;
            }
        }

        return XR_SUCCESS;
    }

    XrSpaceLocationFlags OpenXrRuntime::locateSpace(
        const Space& xrSpace, const Space& xrBaseSpace, XrTime time, XrPosef& pose, XrSpaceVelocity* velocity) const {
        XrPosef spaceToVirtual = Pose::Identity();
        XrSpaceVelocity spaceToVirtualVelocity{};
        XrPosef baseSpaceToVirtual = Pose::Identity();
        XrSpaceVelocity baseSpaceToVirtualVelocity{};
        XrSpaceLocationFlags flags1, flags2, locationFlags;
        if (xrSpace.referenceType != xrBaseSpace.referenceType || (&xrSpace == m_originSpace) != (&xrBaseSpace == m_originSpace) ||
            (xrSpace.referenceType == XR_REFERENCE_SPACE_TYPE_MAX_ENUM &&
             (xrSpace.action != xrBaseSpace.action || xrSpace.subActionPath != xrBaseSpace.subActionPath))) {
            flags1 = locateSpaceToOrigin(xrSpace, time, spaceToVirtual, velocity ? &spaceToVirtualVelocity : nullptr);
            flags2 = locateSpaceToOrigin(
                xrBaseSpace, time, baseSpaceToVirtual, velocity ? &baseSpaceToVirtualVelocity : nullptr);
        } else {
            // Optimize the case of locating against the same reference space or same action space.
            flags1 = flags2 = XR_SPACE_LOCATION_ORIENTATION_VALID_BIT | XR_SPACE_LOCATION_POSITION_VALID_BIT |
                              XR_SPACE_LOCATION_ORIENTATION_TRACKED_BIT | XR_SPACE_LOCATION_POSITION_TRACKED_BIT;
            spaceToVirtual = xrSpace.poseInSpace;
            baseSpaceToVirtual = xrBaseSpace.poseInSpace;
            if (velocity) {
                spaceToVirtualVelocity.velocityFlags = baseSpaceToVirtualVelocity.velocityFlags =
                    XR_SPACE_VELOCITY_ANGULAR_VALID_BIT | XR_SPACE_VELOCITY_LINEAR_VALID_BIT;
                spaceToVirtualVelocity.angularVelocity = spaceToVirtualVelocity.linearVelocity =
                    baseSpaceToVirtualVelocity.angularVelocity = baseSpaceToVirtualVelocity.linearVelocity = {};
            }
        }

        // If either pose is not valid, we cannot locate.
        if (!(Pose::IsPoseValid(flags1) && Pose::IsPoseValid(flags2))) {
            pose = Pose::Identity();
            return 0;
        }

        locationFlags = XR_SPACE_LOCATION_ORIENTATION_VALID_BIT | XR_SPACE_LOCATION_POSITION_VALID_BIT;

        // Both poses need to be tracked for the location to be tracked.
        if (Pose::IsPoseTracked(flags1) && Pose::IsPoseTracked(flags2)) {
            locationFlags |= XR_SPACE_LOCATION_ORIENTATION_TRACKED_BIT | XR_SPACE_LOCATION_POSITION_TRACKED_BIT;
        }

        // Combine the poses.
        pose = Pose::Multiply(spaceToVirtual, Pose::Invert(baseSpaceToVirtual));

        if (velocity) {
            // NewLink: along the base space's axes. LOCAL and STAGE are turned from the headset's stage, which the
            // velocities come in: without this a thrown object left in another direction than the hand's.
            const auto toBase = [&](const XrVector3f& v) {
                XrVector3f turned;
                StoreXrVector3(&turned,
                               DirectX::XMVector3InverseRotate(LoadXrVector3(v),
                                                               LoadXrQuaternion(baseSpaceToVirtual.orientation)));
                return turned;
            };
            velocity->velocityFlags = spaceToVirtualVelocity.velocityFlags & baseSpaceToVirtualVelocity.velocityFlags;
            if (velocity->velocityFlags & XR_SPACE_VELOCITY_ANGULAR_VALID_BIT) {
                velocity->angularVelocity =
                    toBase(spaceToVirtualVelocity.angularVelocity - baseSpaceToVirtualVelocity.angularVelocity);
            }
            if (velocity->velocityFlags & XR_SPACE_VELOCITY_LINEAR_VALID_BIT) {
                // TODO: Does not account for centripetal forces.
                velocity->linearVelocity =
                    toBase(spaceToVirtualVelocity.linearVelocity - baseSpaceToVirtualVelocity.linearVelocity);
            }
        }

        return locationFlags;
    }

    XrSpaceLocationFlags OpenXrRuntime::locateSpaceToOrigin(const Space& xrSpace,
                                                            XrTime time,
                                                            XrPosef& pose,
                                                            XrSpaceVelocity* velocity) const {
        XrSpaceLocationFlags result = 0;

        if (velocity) {
            velocity->angularVelocity = velocity->linearVelocity = {0, 0, 0};
            velocity->velocityFlags = 0;
        }

        if (&xrSpace == m_originSpace) {
            // NewLink: the headset's own stage, which every pose comes in (not the game's STAGE, see below).
            pose = Pose::Identity();
            result = (XR_SPACE_LOCATION_ORIENTATION_VALID_BIT | XR_SPACE_LOCATION_ORIENTATION_TRACKED_BIT |
                      XR_SPACE_LOCATION_POSITION_VALID_BIT | XR_SPACE_LOCATION_POSITION_TRACKED_BIT);
            if (velocity) {
                velocity->velocityFlags = XR_SPACE_VELOCITY_ANGULAR_VALID_BIT | XR_SPACE_VELOCITY_LINEAR_VALID_BIT;
            }
        } else if (xrSpace.referenceType == XR_REFERENCE_SPACE_TYPE_VIEW) {
            // VIEW space if the headset pose.
            result = getHmdPose(time, pose, velocity);
        } else if (xrSpace.referenceType == XR_REFERENCE_SPACE_TYPE_LOCAL ||
                   xrSpace.referenceType == XR_REFERENCE_SPACE_TYPE_LOCAL_FLOOR_EXT ||
                   xrSpace.referenceType == XR_REFERENCE_SPACE_TYPE_STAGE) {
            // LOCAL space is the origin at the head's start position, facing forward. NewLink: the origin is the
            // headset's stage, where the user rarely stands (a seated player is often a metre or more from it):
            // taken from the first valid head pose, yaw only, since games place the player's body at their space's
            // origin. STAGE is that point on the floor too, like LOCAL_FLOOR, as VDXR's STAGE is Oculus' floor
            // origin, which follows recentering.
            // Recentering (see xrWaitFrame) takes the origin again from the head. Locked: applications locate spaces
            // from several threads at once.
            std::unique_lock lock(m_localOriginMutex);
            if (m_recenterRequested.exchange(false)) {
                m_localOrigin.reset();
            }
            if (!m_localOrigin) {
                XrPosef head{};
                if ((getHmdPose(time, head, nullptr) & XR_SPACE_LOCATION_POSITION_VALID_BIT) &&
                    std::abs(head.position.y) > FLT_EPSILON) {
                    const XrQuaternionf& q = head.orientation;
                    // Forward (-z) flattened on the floor gives the yaw.
                    const float fx = -2 * (q.x * q.z + q.w * q.y), fz = -(1 - 2 * (q.x * q.x + q.y * q.y));
                    const float yaw = std::atan2(-fx, -fz);
                    m_localOrigin = XrPosef{{0, std::sin(yaw / 2), 0, std::cos(yaw / 2)}, head.position};
                    Log("LOCAL origin: (%.3f, %.3f, %.3f) in the stage, yaw %.1f degrees\n", head.position.x,
                        head.position.y, head.position.z, yaw * 180 / 3.14159265f);
                }
            }
            pose = m_localOrigin.value_or(Pose::Identity());
            if (xrSpace.referenceType != XR_REFERENCE_SPACE_TYPE_LOCAL) {
                pose.position.y = 0;
            }
            result = (XR_SPACE_LOCATION_ORIENTATION_VALID_BIT | XR_SPACE_LOCATION_ORIENTATION_TRACKED_BIT |
                      XR_SPACE_LOCATION_POSITION_VALID_BIT | XR_SPACE_LOCATION_POSITION_TRACKED_BIT);
            if (velocity) {
                velocity->velocityFlags = XR_SPACE_VELOCITY_ANGULAR_VALID_BIT | XR_SPACE_VELOCITY_LINEAR_VALID_BIT;
            }
        } else if (xrSpace.action != XR_NULL_HANDLE) {
            // Action spaces for motion controllers.
            Action& xrAction = *(Action*)xrSpace.action;
            const ActionSet& xrActionSet = *(ActionSet*)xrAction.actionSet;
            const std::string& subActionPath = getXrPath(xrSpace.subActionPath);
            const bool isActionSetActive = m_activeActionSets.count(xrAction.actionSet);
            for (const auto& source : xrAction.actionSources) {
                if (!startsWith(source.first, subActionPath)) {
                    continue;
                }

                const std::string& fullPath = source.first;
                const auto& value = source.second;
                const bool isHighestPriority =
                    value.sourceIndex == ActionSourceIndex::Invalid ||
                    m_actionSourcePriority[(size_t)value.sourceIndex] == xrActionSet.effectivePriority;
                const bool isBound = isActionSetActive && isHighestPriority;

                if (isBound && isActionEyeTracker(fullPath)) {
                    result = getEyeGazePose(time, pose);
                    break;
                }
                if (isBound) {
                    const bool isGripPose = endsWith(fullPath, "/input/grip/pose") || endsWith(fullPath, "/input/grip");
                    const bool isAimPose = endsWith(fullPath, "/input/aim/pose") || endsWith(fullPath, "/input/aim");
                    const int side = getActionSide(fullPath);
                    if ((isGripPose || isAimPose) && side >= 0) {
                        // NewLink: the headset sends the grip and aim poses of its own OpenXR runtime, no offsets.
                        result = getControllerPose(side, isAimPose, time, pose, velocity);

                        // Per spec we must consistently pick one source. We pick the first one.
                        break;
                    }
                }
            }
        }

        // Apply the offset transform.
        pose = Pose::Multiply(xrSpace.poseInSpace, pose);

        return result;
    }

    // NewLink: the latest tracking sample from the headset (no prediction here: the headset predicts its poses for the
    // pipeline's latency before sending them). The samples handed out are kept, to know which one a picture was
    // rendered with (see composeFrame()).
    XrSpaceLocationFlags OpenXrRuntime::getHmdPose(XrTime time, XrPosef& pose, XrSpaceVelocity* velocity) const {
        XrSpaceLocationFlags locationFlags = 0;

        nlp::Tracking tracking{};
        const bool isTracked = m_server.GetTracking(&tracking) && (tracking.head_flags & 1);
        if (isTracked) {
            locationFlags |= (XR_SPACE_LOCATION_ORIENTATION_VALID_BIT | XR_SPACE_LOCATION_ORIENTATION_TRACKED_BIT |
                              XR_SPACE_LOCATION_POSITION_VALID_BIT | XR_SPACE_LOCATION_POSITION_TRACKED_BIT);
            pose = nlPoseToXrPose(tracking.head);
        }

        std::unique_lock lock(m_viewSamplesMutex);
        if (isTracked) {
            if (m_viewSamples.empty() || m_viewSamples.back().poseTime != tracking.time) {
                m_viewSamples.push_back({pose, tracking.time});
                if (m_viewSamples.size() > 16) {
                    m_viewSamples.pop_front();
                }
            }
        } else {
            if (m_lastValidHmdPose) {
                locationFlags |= XR_SPACE_LOCATION_ORIENTATION_VALID_BIT | XR_SPACE_LOCATION_POSITION_VALID_BIT;
                pose = m_lastValidHmdPose.value();
            } else {
                pose = Pose::Identity();
            }
        }

        m_lastValidHmdPose = pose;

        if (velocity) {
            velocity->velocityFlags = 0;
            if (isTracked && (tracking.head_flags & 2)) {
                velocity->velocityFlags |= XR_SPACE_VELOCITY_ANGULAR_VALID_BIT | XR_SPACE_VELOCITY_LINEAR_VALID_BIT;
                velocity->angularVelocity = {tracking.head_angular_velocity[0],
                                             tracking.head_angular_velocity[1],
                                             tracking.head_angular_velocity[2]};
                velocity->linearVelocity = {tracking.head_linear_velocity[0],
                                            tracking.head_linear_velocity[1],
                                            tracking.head_linear_velocity[2]};
            }
        }

        return locationFlags;
    }

    XrSpaceLocationFlags OpenXrRuntime::getControllerPose(
        int side, bool aim, XrTime time, XrPosef& pose, XrSpaceVelocity* velocity) const {
        XrSpaceLocationFlags locationFlags = 0;

        nlp::Tracking tracking{};
        const bool haveSample = m_server.GetTracking(&tracking);
        const nlp::ControllerState& controller = tracking.hand[side];   // predicted by the server, as the head is
        // ControllerState flags: bit 0 active, bit 1 pose valid, bit 2 velocity valid.
        const bool isTracked = haveSample && (controller.flags & 1) && (controller.flags & 2);
        if (isTracked) {
            locationFlags |= XR_SPACE_LOCATION_ORIENTATION_VALID_BIT | XR_SPACE_LOCATION_POSITION_VALID_BIT |
                             XR_SPACE_LOCATION_ORIENTATION_TRACKED_BIT | XR_SPACE_LOCATION_POSITION_TRACKED_BIT;
            pose = nlPoseToXrPose(aim ? controller.aim : controller.pose);
            // shortcut: a lost controller keeps its last grip pose for both grip and aim spaces; keep the last aim pose too if games point oddly.
            m_lastValidControllerPose[side] = nlPoseToXrPose(controller.pose);
        } else {
            if (m_lastValidControllerPose[side]) {
                locationFlags |= XR_SPACE_LOCATION_ORIENTATION_VALID_BIT | XR_SPACE_LOCATION_POSITION_VALID_BIT;
                pose = m_lastValidControllerPose[side].value();
            } else {
                pose = Pose::Identity();
            }
        }

        if (velocity) {
            velocity->velocityFlags = 0;
            if (isTracked && (controller.flags & 4)) {
                velocity->velocityFlags |= XR_SPACE_VELOCITY_ANGULAR_VALID_BIT | XR_SPACE_VELOCITY_LINEAR_VALID_BIT;
                velocity->angularVelocity = {
                    controller.angular_velocity[0], controller.angular_velocity[1], controller.angular_velocity[2]};
                velocity->linearVelocity = {
                    controller.linear_velocity[0], controller.linear_velocity[1], controller.linear_velocity[2]};
            }
        }

        return locationFlags;
    }

} // namespace newlink_openxr
