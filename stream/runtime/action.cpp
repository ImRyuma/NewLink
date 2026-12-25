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
    namespace {
        // https://registry.khronos.org/OpenXR/specs/1.0/html/xrspec.html#well-formed-path-strings
        bool validateString(const std::string_view& str) {
            for (const auto c : str) {
                if (c < 0 || (!islower(c) && !isdigit(c) && c != '-' && c != '_' && c != '.')) {
                    return false;
                }
            }
            return true;
        }
        bool validatePath(std::string path) {
            if (path.size() < 2 || path[0] != '/' || path[path.size() - 1] == '/') {
                return false;
            }
            path.erase(0, 1);
            size_t pos = 0;
            while (!path.empty()) {
                pos = path.find('/');
                const auto token = pos != std::string::npos ? path.substr(0, pos) : path;
                if (token.empty() || !validateString(token)) {
                    return false;
                }
                bool notADot = false;
                for (const auto c : token) {
                    if (c != '.') {
                        notADot = true;
                    }
                }
                if (!notADot) {
                    return false;
                }
                path.erase(0, std::min(token.size() + 1, path.size()));
            }
            return true;
        }
    } // namespace
    // https://www.khronos.org/registry/OpenXR/specs/1.0/html/xrspec.html#xrStringToPath
    XrResult OpenXrRuntime::xrStringToPath(XrInstance instance, const char* pathString, XrPath* path) {
        if (instance != XR_NULL_PATH && (!m_instanceCreated || instance != (XrInstance)1)) {
            return XR_ERROR_HANDLE_INVALID;
        }
        std::unique_lock lock(m_actionsAndSpacesMutex);
        *path = stringToPath(pathString, true /* validate */);
        if (*path == XR_NULL_PATH) {
            return XR_ERROR_PATH_FORMAT_INVALID;
        }
        return XR_SUCCESS;
    }

    // https://www.khronos.org/registry/OpenXR/specs/1.0/html/xrspec.html#xrPathToString
    XrResult OpenXrRuntime::xrPathToString(
        XrInstance instance, XrPath path, uint32_t bufferCapacityInput, uint32_t* bufferCountOutput, char* buffer) {
        if (instance != XR_NULL_PATH && (!m_instanceCreated || instance != (XrInstance)1)) {
            return XR_ERROR_HANDLE_INVALID;
        }
        std::shared_lock lock(m_actionsAndSpacesMutex);
        const auto it = m_strings.find(path);
        if (it == m_strings.cend()) {
            return XR_ERROR_PATH_INVALID;
        }
        const auto& str = it->second;
        if (bufferCapacityInput && bufferCapacityInput < str.length()) {
            return XR_ERROR_SIZE_INSUFFICIENT;
        }
        *bufferCountOutput = (uint32_t)str.length() + 1;
        if (bufferCapacityInput && buffer) {
            _snprintf_s(buffer, bufferCapacityInput, _TRUNCATE, "%s", str.c_str());
        }
        return XR_SUCCESS;
    }

    // https://www.khronos.org/registry/OpenXR/specs/1.0/html/xrspec.html#xrCreateActionSet
    XrResult OpenXrRuntime::xrCreateActionSet(XrInstance instance,
                                              const XrActionSetCreateInfo* createInfo,
                                              XrActionSet* actionSet) {
        if (createInfo->type != XR_TYPE_ACTION_SET_CREATE_INFO) {
            return XR_ERROR_VALIDATION_FAILURE;
        }
        if (!m_instanceCreated || instance != (XrInstance)1) {
            return XR_ERROR_HANDLE_INVALID;
        }
        const std::string_view name(createInfo->actionSetName);
        if (name.empty()) {
            return XR_ERROR_NAME_INVALID;
        }
        if (!validateString(name)) {
            return XR_ERROR_PATH_FORMAT_INVALID;
        }
        const std::string_view localizedName(createInfo->localizedActionSetName);
        if (localizedName.empty()) {
            return XR_ERROR_LOCALIZED_NAME_INVALID;
        }
        std::unique_lock lock(m_actionsAndSpacesMutex);
        for (const auto& entry : m_actionSets) {
            const ActionSet& xrActionSet = *(ActionSet*)entry;
            if (xrActionSet.name == name) {
                return XR_ERROR_NAME_DUPLICATED;
            }
            if (xrActionSet.localizedName == localizedName) {
                return XR_ERROR_LOCALIZED_NAME_DUPLICATED;
            }
        }
        if (createInfo->priority) {
            OnceLog("Application uses actionset priorities\n");
        }
        // Create the internal struct.
        ActionSet& xrActionSet = *new ActionSet;
        xrActionSet.name = name;
        xrActionSet.localizedName = localizedName;
        xrActionSet.effectivePriority = xrActionSet.priority = createInfo->priority;
        *actionSet = (XrActionSet)&xrActionSet;
        // Maintain a list of known actionsets for validation.
        m_actionSets.insert(*actionSet);
        return XR_SUCCESS;
    }

    // https://www.khronos.org/registry/OpenXR/specs/1.0/html/xrspec.html#xrDestroyActionSet
    XrResult OpenXrRuntime::xrDestroyActionSet(XrActionSet actionSet) {
        std::unique_lock lock(m_actionsAndSpacesMutex);
        if (!m_actionSets.count(actionSet)) {
            return XR_ERROR_HANDLE_INVALID;
        }
        ActionSet* xrActionSet = (ActionSet*)actionSet;
        auto it = m_actions.begin();
        while (it != m_actions.end()) {
            const Action& xrAction = *(Action*)*it;
            if (xrAction.actionSet == actionSet) {
                // We do not delete the action as it might still be used internally (eg: referenced by action spaces).
                it = m_actions.erase(it);
            } else {
                it++;
            }
        }
        delete xrActionSet;
        m_actionSets.erase(actionSet);
        m_attachedActionSets.erase(actionSet);
        return XR_SUCCESS;
    }

    // https://www.khronos.org/registry/OpenXR/specs/1.0/html/xrspec.html#xrCreateAction
    XrResult OpenXrRuntime::xrCreateAction(XrActionSet actionSet,
                                           const XrActionCreateInfo* createInfo,
                                           XrAction* action) {
        if (createInfo->type != XR_TYPE_ACTION_CREATE_INFO) {
            return XR_ERROR_VALIDATION_FAILURE;
        }
        if (createInfo->actionType != XR_ACTION_TYPE_BOOLEAN_INPUT &&
            createInfo->actionType != XR_ACTION_TYPE_FLOAT_INPUT &&
            createInfo->actionType != XR_ACTION_TYPE_POSE_INPUT &&
            createInfo->actionType != XR_ACTION_TYPE_VECTOR2F_INPUT &&
            createInfo->actionType != XR_ACTION_TYPE_VIBRATION_OUTPUT) {
            return XR_ERROR_VALIDATION_FAILURE;
        }
        std::unique_lock lock(m_actionsAndSpacesMutex);
        if (!m_actionSets.count(actionSet)) {
            return XR_ERROR_HANDLE_INVALID;
        }
        if (m_attachedActionSets.count(actionSet)) {
            return XR_ERROR_ACTIONSETS_ALREADY_ATTACHED;
        }
        const std::string_view name(createInfo->actionName);
        if (name.empty()) {
            return XR_ERROR_NAME_INVALID;
        }
        if (!validateString(name)) {
            return XR_ERROR_PATH_FORMAT_INVALID;
        }
        const std::string_view localizedName(createInfo->localizedActionName);
        if (localizedName.empty()) {
            return XR_ERROR_LOCALIZED_NAME_INVALID;
        }
        for (const auto& entry : m_actions) {
            const Action& xrAction = *(Action*)entry;
            if (xrAction.actionSet != actionSet) {
                continue;
            }
            if (xrAction.name == name) {
                return XR_ERROR_NAME_DUPLICATED;
            }
            if (xrAction.localizedName == localizedName) {
                return XR_ERROR_LOCALIZED_NAME_DUPLICATED;
            }
        }
        std::set<XrPath> subactionPaths;
        for (uint32_t i = 0; i < createInfo->countSubactionPaths; i++) {
            const std::string& subactionPath = getXrPath(createInfo->subactionPaths[i]);
            if (subactionPath != "/user/hand/left" && subactionPath != "/user/hand/right" &&
                subactionPath != "/user/gamepad" && subactionPath != "/user/head" &&
                (!has_XR_EXT_eye_gaze_interaction || subactionPath != "/user/eyes_ext")) {
                return XR_ERROR_PATH_UNSUPPORTED;
            }
            if (subactionPaths.count(createInfo->subactionPaths[i])) {
                return XR_ERROR_PATH_UNSUPPORTED;
            }
            subactionPaths.insert(createInfo->subactionPaths[i]);
        }
        // Create the internal struct.
        Action& xrAction = *new Action;
        xrAction.type = createInfo->actionType;
        xrAction.name = name;
        xrAction.localizedName = localizedName;
        xrAction.actionSet = actionSet;
        for (uint32_t i = 0; i < createInfo->countSubactionPaths; i++) {
            xrAction.subactionPaths.insert(createInfo->subactionPaths[i]);
        }
        *action = (XrAction)&xrAction;
        // Maintain a list of known actions for validation.
        m_actions.insert(*action);
        m_actionsForCleanup.insert(*action);
        return XR_SUCCESS;
    }

    // https://www.khronos.org/registry/OpenXR/specs/1.0/html/xrspec.html#xrDestroyAction
    XrResult OpenXrRuntime::xrDestroyAction(XrAction action) {
        std::unique_lock lock(m_actionsAndSpacesMutex);
        if (!m_actions.count(action)) {
            return XR_ERROR_HANDLE_INVALID;
        }
        // We do not delete the action as it might still be used internally (eg: referenced by action spaces).
        m_actions.erase(action);
        return XR_SUCCESS;
    }

    // https://www.khronos.org/registry/OpenXR/specs/1.0/html/xrspec.html#xrSuggestInteractionProfileBindings
    XrResult OpenXrRuntime::xrSuggestInteractionProfileBindings(
        XrInstance instance, const XrInteractionProfileSuggestedBinding* suggestedBindings) {
        if (suggestedBindings->type != XR_TYPE_INTERACTION_PROFILE_SUGGESTED_BINDING) {
            return XR_ERROR_VALIDATION_FAILURE;
        }
        if (!m_instanceCreated || instance != (XrInstance)1) {
            return XR_ERROR_HANDLE_INVALID;
        }
        if (!suggestedBindings->countSuggestedBindings) {
            return XR_ERROR_VALIDATION_FAILURE;
        }
        std::unique_lock lock(m_actionsAndSpacesMutex);
        if (!m_attachedActionSets.empty()) {
            return XR_ERROR_ACTIONSETS_ALREADY_ATTACHED;
        }
        const std::string& interactionProfile = getXrPath(suggestedBindings->interactionProfile);
        Log("Application suggests bindings for profile: %s\n", interactionProfile.c_str());
        if (interactionProfile == "/interaction_profiles/ext/eye_gaze_interaction") {
            if (!has_XR_EXT_eye_gaze_interaction) {
                return XR_ERROR_PATH_UNSUPPORTED;
            }
            // VDXR: the eye tracker does not go through the controller mappings; its actions are bound directly.
            for (uint32_t i = 0; i < suggestedBindings->countSuggestedBindings; i++) {
                if (!isActionEyeTracker(getXrPath(suggestedBindings->suggestedBindings[i].binding))) {
                    return XR_ERROR_PATH_UNSUPPORTED;
                }
            }
            for (uint32_t i = 0; i < suggestedBindings->countSuggestedBindings; i++) {
                const std::string& path = getXrPath(suggestedBindings->suggestedBindings[i].binding);
                Action& xrAction = *(Action*)suggestedBindings->suggestedBindings[i].action;
                ActionSource source{};
                source.realPath = path;
                xrAction.actionSources.insert_or_assign(path, std::move(source));
            }
            m_hasEyeTrackerBindings = true;
            m_currentInteractionProfileDirty = true;
            m_wantedTracking |= nlp::kTrackGaze;
            m_server.WantTracking(m_wantedTracking);
            Log("Eye gaze used\n");
            return XR_SUCCESS;
        }
        {
            // Set up to use the controller mappings when a controller is rebinding.
            const auto checkValidPathIt = m_controllerValidPathsTable.find(interactionProfile);
            if (checkValidPathIt == m_controllerValidPathsTable.cend()) {
                return XR_ERROR_PATH_UNSUPPORTED;
            }
            std::vector<XrActionSuggestedBinding> bindings;
            for (uint32_t i = 0; i < suggestedBindings->countSuggestedBindings; i++) {
                const std::string& path = getXrPath(suggestedBindings->suggestedBindings[i].binding);
                if (getActionSide(path, true) < 0 || !checkValidPathIt->second(path)) {
                    return XR_ERROR_PATH_UNSUPPORTED;
                }
                bindings.push_back(suggestedBindings->suggestedBindings[i]);
            }
            m_suggestedBindings.insert_or_assign(getXrPath(suggestedBindings->interactionProfile), bindings);
        }
        return XR_SUCCESS;
    }

    // https://www.khronos.org/registry/OpenXR/specs/1.0/html/xrspec.html#xrAttachSessionActionSets
    XrResult OpenXrRuntime::xrAttachSessionActionSets(XrSession session,
                                                      const XrSessionActionSetsAttachInfo* attachInfo) {
        if (attachInfo->type != XR_TYPE_SESSION_ACTION_SETS_ATTACH_INFO) {
            return XR_ERROR_VALIDATION_FAILURE;
        }
        if (!attachInfo->countActionSets) {
            return XR_ERROR_VALIDATION_FAILURE;
        }
        if (!m_sessionCreated || session != (XrSession)1) {
            return XR_ERROR_HANDLE_INVALID;
        }
        std::unique_lock lock(m_actionsAndSpacesMutex);
        if (!m_attachedActionSets.empty()) {
            return XR_ERROR_ACTIONSETS_ALREADY_ATTACHED;
        }
        for (uint32_t i = 0; i < attachInfo->countActionSets; i++) {
            if (!m_actionSets.count(attachInfo->actionSets[i])) {
                return XR_ERROR_HANDLE_INVALID;
            }
        }
        for (uint32_t i = 0; i < attachInfo->countActionSets; i++) {
            m_attachedActionSets.insert(attachInfo->actionSets[i]);
            ActionSet& xrActionSet = *(ActionSet*)attachInfo->actionSets[i];
            // Identify all valid subaction paths for the actionset.
            for (const auto& entry : m_actions) {
                const Action& xrAction = *(Action*)entry;
                xrActionSet.subactionPaths.insert(xrAction.subactionPaths.begin(), xrAction.subactionPaths.end());
            }
        }
        return XR_SUCCESS;
    }

    // https://www.khronos.org/registry/OpenXR/specs/1.0/html/xrspec.html#xrGetCurrentInteractionProfile
    XrResult OpenXrRuntime::xrGetCurrentInteractionProfile(XrSession session,
                                                           XrPath topLevelUserPath,
                                                           XrInteractionProfileState* interactionProfile) {
        if (interactionProfile->type != XR_TYPE_INTERACTION_PROFILE_STATE) {
            return XR_ERROR_VALIDATION_FAILURE;
        }
        if (!m_sessionCreated || session != (XrSession)1) {
            return XR_ERROR_HANDLE_INVALID;
        }
        std::shared_lock lock(m_actionsAndSpacesMutex);
        if (m_attachedActionSets.empty()) {
            return XR_ERROR_ACTIONSET_NOT_ATTACHED;
        }
        const auto topLevelPath = getXrPath(topLevelUserPath);
        if (topLevelPath.empty() || topLevelPath == "<unknown>") {
            return XR_ERROR_PATH_INVALID;
        }
        interactionProfile->interactionProfile = XR_NULL_PATH;
        if (topLevelPath == "/user/hand/left" || topLevelPath == "/user/hand/right") {
            interactionProfile->interactionProfile = m_currentInteractionProfile[getActionSide(topLevelPath)];
        } else if (topLevelPath == "/user/eyes_ext") {
            if (m_hasEyeTrackerBindings) {
                interactionProfile->interactionProfile =
                    stringToPath("/interaction_profiles/ext/eye_gaze_interaction", false /* validate */);
            }
        } else if (topLevelPath == "/user/head" || topLevelPath == "/user/gamepad") {
        } else {
            return XR_ERROR_PATH_UNSUPPORTED;
        }
        return XR_SUCCESS;
    }

    // https://www.khronos.org/registry/OpenXR/specs/1.0/html/xrspec.html#xrGetActionStateBoolean
    XrResult OpenXrRuntime::xrGetActionStateBoolean(XrSession session,
                                                    const XrActionStateGetInfo* getInfo,
                                                    XrActionStateBoolean* state) {
        if (getInfo->type != XR_TYPE_ACTION_STATE_GET_INFO || state->type != XR_TYPE_ACTION_STATE_BOOLEAN) {
            return XR_ERROR_VALIDATION_FAILURE;
        }
        if (!m_sessionCreated || session != (XrSession)1) {
            return XR_ERROR_HANDLE_INVALID;
        }
        std::unique_lock lock(m_actionsAndSpacesMutex);
        if (!m_actions.count(getInfo->action)) {
            return XR_ERROR_HANDLE_INVALID;
        }
        Action& xrAction = *(Action*)getInfo->action;
        if (xrAction.type != XR_ACTION_TYPE_BOOLEAN_INPUT) {
            return XR_ERROR_ACTION_TYPE_MISMATCH;
        }
        if (!m_attachedActionSets.count(xrAction.actionSet)) {
            return XR_ERROR_ACTIONSET_NOT_ATTACHED;
        }
        const ActionSet& xrActionSet = *(ActionSet*)xrAction.actionSet;
        if (getInfo->subactionPath != XR_NULL_PATH) {
            if (m_strings.find(getInfo->subactionPath) == m_strings.cend()) {
                return XR_ERROR_PATH_INVALID;
            }
            if (!xrAction.subactionPaths.count(getInfo->subactionPath)) {
                return XR_ERROR_PATH_UNSUPPORTED;
            }
        }
        std::optional<bool> combinedState;
        const std::string& subActionPath = getXrPath(getInfo->subactionPath);
        const int subActionSide = std::max(0, getActionSide(subActionPath));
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
            const bool isBound =
                isActionSetActive && isHighestPriority && (value.buttonMap != nullptr || value.floatValue != nullptr);
            // We only support hands paths, not gamepad etc.
            const int side = getActionSide(fullPath);
            if (isBound && side >= 0) {
                if (m_isControllerActive[side]) {
                    // Per spec, the combined state is the OR of all values.
                    if (value.buttonMap) {
                        combinedState = combinedState.value_or(false) || *value.buttonMap & value.buttonType;
                    } else if (value.floatValue) {
                        combinedState = combinedState.value_or(false) || value.floatValue[side] > 0.5f;
                    }
                }
            }
        }
        state->isActive = combinedState ? XR_TRUE : XR_FALSE;
        if (combinedState) {
            state->currentState = combinedState.value();
            state->changedSinceLastSync = xrActionSet.generation == xrAction.lastChangedGeneration[subActionSide] ||
                                          !!state->currentState != xrAction.lastBoolValue[subActionSide];
            state->lastChangeTime = state->changedSinceLastSync
                                        ? xrActionSet.cachedInputState.time
                                        : xrAction.lastBoolValueChangedTime[subActionSide];
        } else {
            state->currentState = state->changedSinceLastSync = XR_FALSE;
            state->lastChangeTime = 0;
        }
        if (state->changedSinceLastSync) {
            xrAction.lastBoolValue[subActionSide] = state->currentState;
            xrAction.lastBoolValueChangedTime[subActionSide] = state->lastChangeTime;
            xrAction.lastChangedGeneration[subActionSide] = xrActionSet.generation;
        }
        return XR_SUCCESS;
    }

    // https://www.khronos.org/registry/OpenXR/specs/1.0/html/xrspec.html#xrGetActionStateFloat
    XrResult OpenXrRuntime::xrGetActionStateFloat(XrSession session,
                                                  const XrActionStateGetInfo* getInfo,
                                                  XrActionStateFloat* state) {
        if (getInfo->type != XR_TYPE_ACTION_STATE_GET_INFO || state->type != XR_TYPE_ACTION_STATE_FLOAT) {
            return XR_ERROR_VALIDATION_FAILURE;
        }
        if (!m_sessionCreated || session != (XrSession)1) {
            return XR_ERROR_HANDLE_INVALID;
        }
        std::unique_lock lock(m_actionsAndSpacesMutex);
        if (!m_actions.count(getInfo->action)) {
            return XR_ERROR_HANDLE_INVALID;
        }
        Action& xrAction = *(Action*)getInfo->action;
        if (xrAction.type != XR_ACTION_TYPE_FLOAT_INPUT) {
            return XR_ERROR_ACTION_TYPE_MISMATCH;
        }
        if (!m_attachedActionSets.count(xrAction.actionSet)) {
            return XR_ERROR_ACTIONSET_NOT_ATTACHED;
        }
        const ActionSet& xrActionSet = *(ActionSet*)xrAction.actionSet;
        if (getInfo->subactionPath != XR_NULL_PATH) {
            if (m_strings.find(getInfo->subactionPath) == m_strings.cend()) {
                return XR_ERROR_PATH_INVALID;
            }
            if (!xrAction.subactionPaths.count(getInfo->subactionPath)) {
                return XR_ERROR_PATH_UNSUPPORTED;
            }
        }
        std::optional<float> combinedState;
        const std::string& subActionPath = getXrPath(getInfo->subactionPath);
        const int subActionSide = std::max(0, getActionSide(subActionPath));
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
            const bool isBound =
                isActionSetActive && isHighestPriority &&
                (value.floatValue != nullptr || (value.vector2fValue != nullptr && value.vector2fIndex >= 0) ||
                 value.buttonMap != nullptr);
            // We only support hands paths, not gamepad etc.
            const int side = getActionSide(fullPath);
            if (isBound && side >= 0) {
                if (m_isControllerActive[side]) {
                    // Per spec, the combined state is the absolute maximum of all values.
                    if (value.floatValue) {
                        combinedState = std::max(combinedState.value_or(-std::numeric_limits<float>::infinity()),
                                                 value.floatValue[side]);
                    } else if (value.buttonMap) {
                        combinedState = std::max(combinedState.value_or(-std::numeric_limits<float>::infinity()),
                                                 *value.buttonMap & value.buttonType ? 1.f : 0.f);
                    } else if (value.vector2fValue) {
                        combinedState = std::max(combinedState.value_or(-std::numeric_limits<float>::infinity()),
                                                 value.vector2fIndex == 0 ? value.vector2fValue[side].x
                                                                          : value.vector2fValue[side].y);
                    }
                }
            }
        }
        state->isActive = combinedState ? XR_TRUE : XR_FALSE;
        if (combinedState) {
            state->currentState = combinedState.value();
            state->changedSinceLastSync = xrActionSet.generation == xrAction.lastChangedGeneration[subActionSide] ||
                                          state->currentState != xrAction.lastFloatValue[subActionSide];
            state->lastChangeTime = state->changedSinceLastSync
                                        ? xrActionSet.cachedInputState.time
                                        : xrAction.lastFloatValueChangedTime[subActionSide];
        } else {
            state->currentState = 0.0f;
            state->changedSinceLastSync = XR_FALSE;
            state->lastChangeTime = 0;
        }
        if (state->changedSinceLastSync) {
            xrAction.lastFloatValue[subActionSide] = state->currentState;
            xrAction.lastFloatValueChangedTime[subActionSide] = state->lastChangeTime;
            xrAction.lastChangedGeneration[subActionSide] = xrActionSet.generation;
        }
        return XR_SUCCESS;
    }

    // https://www.khronos.org/registry/OpenXR/specs/1.0/html/xrspec.html#xrGetActionStateVector2f
    XrResult OpenXrRuntime::xrGetActionStateVector2f(XrSession session,
                                                     const XrActionStateGetInfo* getInfo,
                                                     XrActionStateVector2f* state) {
        if (getInfo->type != XR_TYPE_ACTION_STATE_GET_INFO || state->type != XR_TYPE_ACTION_STATE_VECTOR2F) {
            return XR_ERROR_VALIDATION_FAILURE;
        }
        if (!m_sessionCreated || session != (XrSession)1) {
            return XR_ERROR_HANDLE_INVALID;
        }
        std::unique_lock lock(m_actionsAndSpacesMutex);
        if (!m_actions.count(getInfo->action)) {
            return XR_ERROR_HANDLE_INVALID;
        }
        Action& xrAction = *(Action*)getInfo->action;
        if (xrAction.type != XR_ACTION_TYPE_VECTOR2F_INPUT) {
            return XR_ERROR_ACTION_TYPE_MISMATCH;
        }
        if (!m_attachedActionSets.count(xrAction.actionSet)) {
            return XR_ERROR_ACTIONSET_NOT_ATTACHED;
        }
        const ActionSet& xrActionSet = *(ActionSet*)xrAction.actionSet;
        if (getInfo->subactionPath != XR_NULL_PATH) {
            if (m_strings.find(getInfo->subactionPath) == m_strings.cend()) {
                return XR_ERROR_PATH_INVALID;
            }
            if (!xrAction.subactionPaths.count(getInfo->subactionPath)) {
                return XR_ERROR_PATH_UNSUPPORTED;
            }
        }
        std::optional<XrVector2f> combinedState;
        const std::string& subActionPath = getXrPath(getInfo->subactionPath);
        const int subActionSide = std::max(0, getActionSide(subActionPath));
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
            const bool isBound = isActionSetActive && isHighestPriority && value.vector2fValue != nullptr;
            // We only support hands paths, not gamepad etc.
            const int side = getActionSide(fullPath);
            if (isBound && side >= 0) {
                if (m_isControllerActive[side] && value.vector2fValue) {
                    // Per spec, the combined state if the one of the vector with the longest length.
                    const float l1 = combinedState ? sqrt(combinedState.value().x * combinedState.value().x +
                                                          combinedState.value().y * combinedState.value().y)
                                                   : 0.f;
                    const XrVector2f vector2fValue = {value.vector2fValue[side].x, value.vector2fValue[side].y};
                    const float l2 = sqrt(vector2fValue.x * vector2fValue.x + vector2fValue.y * vector2fValue.y);
                    if (l2 >= l1) {
                        combinedState = vector2fValue;
                    }
                }
            }
        }
        state->isActive = combinedState ? XR_TRUE : XR_FALSE;
        if (combinedState) {
            state->currentState = combinedState.value();
            state->changedSinceLastSync = xrActionSet.generation == xrAction.lastChangedGeneration[subActionSide] ||
                                          state->currentState.x != xrAction.lastVector2fValue[subActionSide].x ||
                                          state->currentState.y != xrAction.lastVector2fValue[subActionSide].y;
            state->lastChangeTime = state->changedSinceLastSync
                                        ? xrActionSet.cachedInputState.time
                                        : xrAction.lastVector2fValueChangedTime[subActionSide];
        } else {
            state->currentState = {0.0f, 0.0f};
            state->changedSinceLastSync = XR_FALSE;
            state->lastChangeTime = 0;
        }
        if (state->changedSinceLastSync) {
            xrAction.lastVector2fValue[subActionSide] = state->currentState;
            xrAction.lastVector2fValueChangedTime[subActionSide] = state->lastChangeTime;
            xrAction.lastChangedGeneration[subActionSide] = xrActionSet.generation;
        }
        return XR_SUCCESS;
    }

    // https://www.khronos.org/registry/OpenXR/specs/1.0/html/xrspec.html#xrGetActionStatePose
    XrResult OpenXrRuntime::xrGetActionStatePose(XrSession session,
                                                 const XrActionStateGetInfo* getInfo,
                                                 XrActionStatePose* state) {
        if (getInfo->type != XR_TYPE_ACTION_STATE_GET_INFO || state->type != XR_TYPE_ACTION_STATE_POSE) {
            return XR_ERROR_VALIDATION_FAILURE;
        }
        if (!m_sessionCreated || session != (XrSession)1) {
            return XR_ERROR_HANDLE_INVALID;
        }
        std::unique_lock lock(m_actionsAndSpacesMutex);
        if (!m_actions.count(getInfo->action)) {
            return XR_ERROR_HANDLE_INVALID;
        }
        Action& xrAction = *(Action*)getInfo->action;
        if (xrAction.type != XR_ACTION_TYPE_POSE_INPUT) {
            return XR_ERROR_ACTION_TYPE_MISMATCH;
        }
        if (!m_attachedActionSets.count(xrAction.actionSet)) {
            return XR_ERROR_ACTIONSET_NOT_ATTACHED;
        }
        const ActionSet& xrActionSet = *(ActionSet*)xrAction.actionSet;
        if (getInfo->subactionPath != XR_NULL_PATH) {
            if (m_strings.find(getInfo->subactionPath) == m_strings.cend()) {
                return XR_ERROR_PATH_INVALID;
            }
            if (!xrAction.subactionPaths.count(getInfo->subactionPath)) {
                return XR_ERROR_PATH_UNSUPPORTED;
            }
        }
        const std::string& subActionPath = getXrPath(getInfo->subactionPath);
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
            // We only support hands paths and the eye tracker, not gamepad etc.
            if (isActionEyeTracker(fullPath)) {
                XrPosef unused;
                state->isActive = (isBound && getEyeGazePose(nowXrTime(), unused)) ? XR_TRUE : XR_FALSE;
                break;
            }
            const int side = getActionSide(fullPath);
            if (side >= 0) {
                state->isActive = (isBound && m_isControllerActive[side]) ? XR_TRUE : XR_FALSE;
                // Per spec we must consistently pick one source. We pick the first one.
                break;
            }
        }
        return XR_SUCCESS;
    }

    // https://www.khronos.org/registry/OpenXR/specs/1.0/html/xrspec.html#xrSyncActions
    XrResult OpenXrRuntime::xrSyncActions(XrSession session, const XrActionsSyncInfo* syncInfo) {
        if (syncInfo->type != XR_TYPE_ACTIONS_SYNC_INFO) {
            return XR_ERROR_VALIDATION_FAILURE;
        }
        if (!m_sessionCreated || session != (XrSession)1) {
            return XR_ERROR_HANDLE_INVALID;
        }
        const XrActiveActionSetPrioritiesEXT* activePriorities = nullptr;
        const XrBaseInStructure* entry = reinterpret_cast<const XrBaseInStructure*>(syncInfo->next);
        while (entry) {
            switch (entry->type) {
            case XR_TYPE_ACTIVE_ACTION_SET_PRIORITIES_EXT:
                activePriorities = reinterpret_cast<const XrActiveActionSetPrioritiesEXT*>(entry);
                break;
            }
            entry = reinterpret_cast<const XrBaseInStructure*>(entry->next);
        }
        // TODO: Try to reduce contention here.
        std::unique_lock lock(m_actionsAndSpacesMutex);
        m_activeActionSets.clear();
        uint32_t maxPriority = UINT32_MAX;
        uint32_t minPriority = 0;
        bool doSide[xr::Side::Count] = {false, false};
        for (uint32_t i = 0; i < syncInfo->countActiveActionSets; i++) {
            if (!m_attachedActionSets.count(syncInfo->activeActionSets[i].actionSet)) {
                return XR_ERROR_ACTIONSET_NOT_ATTACHED;
            }
            if (syncInfo->activeActionSets[i].subactionPath == XR_NULL_PATH) {
                doSide[xr::Side::Left] = doSide[xr::Side::Right] = true;
            } else {
                const ActionSet& xrActionSet = *(ActionSet*)syncInfo->activeActionSets[i].actionSet;
                if (!xrActionSet.subactionPaths.count(syncInfo->activeActionSets[i].subactionPath)) {
                    return XR_ERROR_PATH_UNSUPPORTED;
                }
                const int side = getActionSide(getXrPath(syncInfo->activeActionSets[i].subactionPath));
                if (side == xr::Side::Left || side == xr::Side::Right) {
                    doSide[side] = true;
                }
            }
            ActionSet& xrActionSet = *(ActionSet*)syncInfo->activeActionSets[i].actionSet;
            maxPriority = std::min(maxPriority, xrActionSet.priority);
            minPriority = std::max(minPriority, xrActionSet.priority);
            xrActionSet.effectivePriority = xrActionSet.priority;
            m_activeActionSets.insert(syncInfo->activeActionSets[i].actionSet);
        }
        if (has_XR_EXT_active_action_set_priority && activePriorities) {
            for (uint32_t i = 0; i < activePriorities->actionSetPriorityCount; i++) {
                if (m_activeActionSets.count(activePriorities->actionSetPriorities[i].actionSet)) {
                    ActionSet& xrActionSet = *(ActionSet*)activePriorities->actionSetPriorities[i].actionSet;
                    const auto priority = activePriorities->actionSetPriorities[i].priorityOverride;
                    maxPriority = std::min(maxPriority, priority);
                    minPriority = std::max(minPriority, priority);
                    xrActionSet.effectivePriority = priority;
                }
            }
        }
        if (m_sessionState != XR_SESSION_STATE_FOCUSED) {
            return XR_SESSION_NOT_FOCUSED;
        }
        for (size_t i = 0; i < (size_t)ActionSourceIndex::Count; i++) {
            m_actionSourcePriority[i] = 0;
        }
        // Determine highest actionset priority for each action's bound source.
        if (syncInfo->countActiveActionSets) {
            if (minPriority != maxPriority) {
                for (auto it = m_actions.begin(); it != m_actions.end(); it++) {
                    const Action& xrAction = *(Action*)*it;
                    for (const auto& source : xrAction.actionSources) {
                        const auto sourceIndex = source.second.sourceIndex;
                        if (sourceIndex != ActionSourceIndex::Invalid) {
                            if (m_activeActionSets.count(xrAction.actionSet)) {
                                const ActionSet& xrActionSet = *(ActionSet*)xrAction.actionSet;
                                m_actionSourcePriority[(size_t)sourceIndex] = std::max(
                                    m_actionSourcePriority[(size_t)sourceIndex], xrActionSet.effectivePriority);
                            }
                        }
                    }
                }
            } else {
                for (size_t i = 0; i < std::size(m_actionSourcePriority); i++) {
                    m_actionSourcePriority[i] = minPriority;
                }
            }
        }
        // Latch the state of all inputs, and we will let the further calls to xrGetActionState*() do the triage.
        // NewLink: from the headset's latest tracking sample.
        nlp::Tracking tracking{};
        const bool haveSample = m_server.GetTracking(&tracking);
        nlp::ExtraInputs extra{};
        m_server.GetExtraInputs(&extra);
        m_cachedInputState = {};
        m_cachedInputState.time = nowXrTime();
        for (uint32_t side = 0; side < xr::Side::Count; side++) {
            const nlp::ControllerState& controller = tracking.hand[side];
            const bool isActive = haveSample && (controller.flags & 1);
            if (isActive) {
                const uint32_t b = controller.buttons;
                const bool left = side == xr::Side::Left;
                const auto set = [&](uint32_t& mask, uint32_t bit, bool on) {
                    if (on) {
                        mask |= bit;
                    }
                };
                set(m_cachedInputState.buttons, left ? Input_X : Input_A, b & nlp::kBtnA);
                set(m_cachedInputState.buttons, left ? Input_Y : Input_B, b & nlp::kBtnB);
                set(m_cachedInputState.buttons, left ? Input_Menu : Input_System, b & nlp::kBtnMenu);
                set(m_cachedInputState.buttons, left ? Input_LThumb : Input_RThumb, b & nlp::kBtnStickClick);
                set(m_cachedInputState.touches, left ? Input_LIndexTrigger : Input_RIndexTrigger, b & nlp::kBtnTriggerTouch);
                set(m_cachedInputState.touches, left ? Input_LThumb : Input_RThumb, b & nlp::kBtnStickTouch);
                m_cachedInputState.trigger[side] = controller.trigger;
                m_cachedInputState.squeeze[side] = controller.grip;
                m_cachedInputState.thumbrestForce[side] = extra.hand[side].thumbrest_force;
                m_cachedInputState.stylusForce[side] = extra.hand[side].stylus_force;
                m_cachedInputState.triggerForce[side] = extra.hand[side].trigger_force;
                m_cachedInputState.triggerCurl[side] = extra.hand[side].trigger_curl;
                m_cachedInputState.triggerSlide[side] = extra.hand[side].trigger_slide;
                m_cachedInputState.thumbstick[side] = {controller.stick_x, controller.stick_y};
            }
            if (!doSide[side]) {
                continue;
            }
            const auto lastControllerType = m_cachedControllerType[side];
            if (isActive) {
                const uint8_t kind = extra.hand[side].controller;
                m_cachedControllerType[side] = kind == nlp::kTouchPro    ? "touch_pro_controller"
                                               : kind == nlp::kTouchPlus ? "touch_plus_controller"
                                                                         : "touch_controller";
                m_isControllerActive[side] = true;
            } else {
                m_cachedControllerType[side].clear();
                m_isControllerActive[side] = false;
                m_lastValidControllerPose[side].reset();
            }
            // Look for changes in controller/interaction profiles.
            if (lastControllerType != m_cachedControllerType[side]) {
                if (!m_cachedControllerType[side].empty()) {
                    Log("Detected controller: %s (%s)\n",
                        m_cachedControllerType[side].c_str(),
                        side == 0 ? "Left" : "Right");
                }
                rebindControllerActions(side);
            }
        }
        // Propagate the input state to the entire action state.
        for (uint32_t i = 0; i < syncInfo->countActiveActionSets; i++) {
            ActionSet& xrActionSet = *(ActionSet*)syncInfo->activeActionSets[i].actionSet;
            xrActionSet.cachedInputState = m_cachedInputState;
            xrActionSet.generation++;
        }
        return XR_SUCCESS;
    }

    // https://www.khronos.org/registry/OpenXR/specs/1.0/html/xrspec.html#xrEnumerateBoundSourcesForAction
    XrResult OpenXrRuntime::xrEnumerateBoundSourcesForAction(XrSession session,
                                                             const XrBoundSourcesForActionEnumerateInfo* enumerateInfo,
                                                             uint32_t sourceCapacityInput,
                                                             uint32_t* sourceCountOutput,
                                                             XrPath* sources) {
        if (enumerateInfo->type != XR_TYPE_BOUND_SOURCES_FOR_ACTION_ENUMERATE_INFO) {
            return XR_ERROR_VALIDATION_FAILURE;
        }
        if (!m_sessionCreated || session != (XrSession)1) {
            return XR_ERROR_HANDLE_INVALID;
        }
        std::shared_lock lock(m_actionsAndSpacesMutex);
        if (!m_actions.count(enumerateInfo->action)) {
            return XR_ERROR_HANDLE_INVALID;
        }
        Action& xrAction = *(Action*)enumerateInfo->action;
        if (!m_attachedActionSets.count(xrAction.actionSet)) {
            return XR_ERROR_ACTIONSET_NOT_ATTACHED;
        }
        if (sourceCapacityInput && sourceCapacityInput < xrAction.actionSources.size()) {
            return XR_ERROR_SIZE_INSUFFICIENT;
        }
        *sourceCountOutput = (uint32_t)xrAction.actionSources.size();
        if (sourceCapacityInput && sources) {
            uint32_t i = 0;
            for (const auto& source : xrAction.actionSources) {
                sources[i] = stringToPath(source.second.realPath.c_str());
                i++;
            }
        }
        return XR_SUCCESS;
    }

    // https://www.khronos.org/registry/OpenXR/specs/1.0/html/xrspec.html#xrGetInputSourceLocalizedName
    XrResult OpenXrRuntime::xrGetInputSourceLocalizedName(XrSession session,
                                                          const XrInputSourceLocalizedNameGetInfo* getInfo,
                                                          uint32_t bufferCapacityInput,
                                                          uint32_t* bufferCountOutput,
                                                          char* buffer) {
        if (getInfo->type != XR_TYPE_INPUT_SOURCE_LOCALIZED_NAME_GET_INFO) {
            return XR_ERROR_VALIDATION_FAILURE;
        }
        if (!m_sessionCreated || session != (XrSession)1) {
            return XR_ERROR_HANDLE_INVALID;
        }
        std::shared_lock lock(m_actionsAndSpacesMutex);
        if (m_attachedActionSets.empty()) {
            return XR_ERROR_ACTIONSET_NOT_ATTACHED;
        }
        if (!getInfo->whichComponents) {
            return XR_ERROR_VALIDATION_FAILURE;
        }
        const std::string path = getXrPath(getInfo->sourcePath);
        if (path.empty() || path == "<unknown>") {
            return XR_ERROR_PATH_INVALID;
        }
        // Build the string.
        std::string localizedName;
        const int side = getActionSide(path);
        if (side >= 0) {
            bool needSpace = false;
            if ((getInfo->whichComponents & XR_INPUT_SOURCE_LOCALIZED_NAME_USER_PATH_BIT)) {
                localizedName += side == 0 ? "Left Hand" : "Right Hand";
                needSpace = true;
            }
            if ((getInfo->whichComponents & XR_INPUT_SOURCE_LOCALIZED_NAME_INTERACTION_PROFILE_BIT)) {
                if (needSpace) {
                    localizedName += " ";
                }
                localizedName += m_localizedControllerType[side];
                needSpace = true;
            }
            if ((getInfo->whichComponents & XR_INPUT_SOURCE_LOCALIZED_NAME_COMPONENT_BIT)) {
                if (needSpace) {
                    localizedName += " ";
                }
                const char* extraName = mapTouchExtraInput(path, nullptr);
                localizedName += extraName ? extraName : getTouchControllerLocalizedSourceName(path);
                needSpace = true;
            }
        }
        if (bufferCapacityInput && bufferCapacityInput < localizedName.length()) {
            return XR_ERROR_SIZE_INSUFFICIENT;
        }
        *bufferCountOutput = (uint32_t)localizedName.length() + 1;
        if (bufferCapacityInput && buffer) {
            _snprintf_s(buffer, bufferCapacityInput, _TRUNCATE, "%s", localizedName.c_str());
        }
        return XR_SUCCESS;
    }

    // https://www.khronos.org/registry/OpenXR/specs/1.0/html/xrspec.html#xrApplyHapticFeedback
    XrResult OpenXrRuntime::xrApplyHapticFeedback(XrSession session,
                                                  const XrHapticActionInfo* hapticActionInfo,
                                                  const XrHapticBaseHeader* hapticFeedback) {
        if (hapticActionInfo->type != XR_TYPE_HAPTIC_ACTION_INFO) {
            return XR_ERROR_VALIDATION_FAILURE;
        }
        if (!m_sessionCreated || session != (XrSession)1) {
            return XR_ERROR_HANDLE_INVALID;
        }
        std::unique_lock lock(m_actionsAndSpacesMutex);
        if (!m_actions.count(hapticActionInfo->action)) {
            return XR_ERROR_HANDLE_INVALID;
        }
        Action& xrAction = *(Action*)hapticActionInfo->action;
        if (xrAction.type != XR_ACTION_TYPE_VIBRATION_OUTPUT) {
            return XR_ERROR_ACTION_TYPE_MISMATCH;
        }
        if (!m_attachedActionSets.count(xrAction.actionSet)) {
            return XR_ERROR_ACTIONSET_NOT_ATTACHED;
        }
        if (m_sessionState != XR_SESSION_STATE_FOCUSED) {
            return XR_SESSION_NOT_FOCUSED;
        }
        if (hapticActionInfo->subactionPath != XR_NULL_PATH) {
            if (m_strings.find(hapticActionInfo->subactionPath) == m_strings.cend()) {
                return XR_ERROR_PATH_INVALID;
            }
            if (!xrAction.subactionPaths.count(hapticActionInfo->subactionPath)) {
                return XR_ERROR_PATH_UNSUPPORTED;
            }
        }
        const std::string& subActionPath = getXrPath(hapticActionInfo->subactionPath);
        for (const auto& source : xrAction.actionSources) {
            if (!startsWith(source.first, subActionPath)) {
                continue;
            }
            const std::string& fullPath = source.first;
            const int motor = endsWith(fullPath, "/output/haptic_trigger") ? nlp::kMotorTrigger
                              : endsWith(fullPath, "/output/haptic_thumb") ? nlp::kMotorThumb
                                                                           : -1;
            const bool isOutput = motor >= 0 || endsWith(fullPath, "/output/haptic");
            // We only support hands paths, not gamepad etc.
            const int side = getActionSide(fullPath);
            if (isOutput && side >= 0) {
                const XrHapticBaseHeader* entry = reinterpret_cast<const XrHapticBaseHeader*>(hapticFeedback);
                while (entry) {
                    if (entry->type == XR_TYPE_HAPTIC_VIBRATION) {
                        const XrHapticVibration* vibration = reinterpret_cast<const XrHapticVibration*>(entry);
                        // NewLink: one pulse; XR_MIN_HAPTIC_DURATION (-1) and short pulses last 20 ms, an
                        // infinite one 10 s unless stopped.
                        const XrDuration duration =
                            vibration->duration <= 0 ? 20'000'000
                                                     : std::clamp(vibration->duration, (XrDuration)20'000'000,
                                                                  (XrDuration)10'000'000'000);
                        const float frequency =
                            vibration->frequency == XR_FREQUENCY_UNSPECIFIED ? 0.f : vibration->frequency;
                        if (motor >= 0) {
                            m_server.SetLocalVibration(
                                side, uint8_t(motor), vibration->amplitude, duration / 1e9f, frequency);
                        } else {
                            m_server.SetVibration(side, vibration->amplitude, duration / 1e9f, frequency);
                        }
                        break;
                    }
                    entry = reinterpret_cast<const XrHapticBaseHeader*>(entry->next);
                }
            }
        }
        return XR_SUCCESS;
    }

    // https://www.khronos.org/registry/OpenXR/specs/1.0/html/xrspec.html#xrStopHapticFeedback
    XrResult OpenXrRuntime::xrStopHapticFeedback(XrSession session, const XrHapticActionInfo* hapticActionInfo) {
        if (hapticActionInfo->type != XR_TYPE_HAPTIC_ACTION_INFO) {
            return XR_ERROR_VALIDATION_FAILURE;
        }
        if (!m_sessionCreated || session != (XrSession)1) {
            return XR_ERROR_HANDLE_INVALID;
        }
        std::unique_lock lock(m_actionsAndSpacesMutex);
        if (!m_actions.count(hapticActionInfo->action)) {
            return XR_ERROR_HANDLE_INVALID;
        }
        Action& xrAction = *(Action*)hapticActionInfo->action;
        if (xrAction.type != XR_ACTION_TYPE_VIBRATION_OUTPUT) {
            return XR_ERROR_ACTION_TYPE_MISMATCH;
        }
        if (!m_attachedActionSets.count(xrAction.actionSet)) {
            return XR_ERROR_ACTIONSET_NOT_ATTACHED;
        }
        if (hapticActionInfo->subactionPath != XR_NULL_PATH) {
            if (m_strings.find(hapticActionInfo->subactionPath) == m_strings.cend()) {
                return XR_ERROR_PATH_INVALID;
            }
            if (!xrAction.subactionPaths.count(hapticActionInfo->subactionPath)) {
                return XR_ERROR_PATH_UNSUPPORTED;
            }
        }
        const std::string& subActionPath = getXrPath(hapticActionInfo->subactionPath);
        for (const auto& source : xrAction.actionSources) {
            if (!startsWith(source.first, subActionPath)) {
                continue;
            }
            const std::string& fullPath = source.first;
            const int motor = endsWith(fullPath, "/output/haptic_trigger") ? nlp::kMotorTrigger
                              : endsWith(fullPath, "/output/haptic_thumb") ? nlp::kMotorThumb
                                                                           : -1;
            const bool isOutput = motor >= 0 || endsWith(fullPath, "/output/haptic");
            // We only support hands paths, not gamepad etc.
            const int side = getActionSide(fullPath);
            if (isOutput && side >= 0) {
                if (motor >= 0) {
                    m_server.SetLocalVibration(side, uint8_t(motor), 0.f, 0.f, 0.f);
                } else {
                    m_server.SetVibration(side, 0.f, 0.f, 0.f);
                }
            }
        }
        // We do this at the very end to avoid any haptics to continue infinitely.
        if (m_sessionState != XR_SESSION_STATE_FOCUSED) {
            return XR_SESSION_NOT_FOCUSED;
        }
        return XR_SUCCESS;
    }

    // Update all actions with the appropriate bindings for the controller.
    void OpenXrRuntime::rebindControllerActions(int side) {
        std::string preferredInteractionProfile;
        std::string actualInteractionProfile;
        // Remove all old bindings for this controller.
        for (const auto& action : m_actions) {
            Action& xrAction = *(Action*)action;
            for (auto it = xrAction.actionSources.begin(); it != xrAction.actionSources.end();) {
                if (getActionSide(it->first) == side) {
                    it = xrAction.actionSources.erase(it);
                } else {
                    it++;
                }
            }
        }
        if (!m_cachedControllerType[side].empty()) {
            preferredInteractionProfile = "/interaction_profiles/oculus/touch_controller";
            m_localizedControllerType[side] = "Touch Controller";
            // Touch Pro and Touch Plus show as themselves to an application that has bindings for them.
            const std::string ownProfile = "/interaction_profiles/meta/" + m_cachedControllerType[side];
            if (m_suggestedBindings.count(ownProfile)) {
                preferredInteractionProfile = ownProfile;
            }
            // Try to map with the preferred bindings.
            auto bindings = m_suggestedBindings.find(preferredInteractionProfile);
            if (bindings != m_suggestedBindings.cend()) {
                actualInteractionProfile = preferredInteractionProfile;
            }
            if (bindings == m_suggestedBindings.cend()) {
                // The preferred profile is not bound. All fallback profiles are remapped onto the Touch Controller
                // input state.
                // In order of preference.
                if (m_suggestedBindings.find("/interaction_profiles/oculus/touch_controller") !=
                    m_suggestedBindings.cend()) {
                    actualInteractionProfile = "/interaction_profiles/oculus/touch_controller";
                } else if (m_suggestedBindings.find("/interaction_profiles/microsoft/motion_controller") !=
                           m_suggestedBindings.cend()) {
                    actualInteractionProfile = "/interaction_profiles/microsoft/motion_controller";
                } else if (m_suggestedBindings.find("/interaction_profiles/valve/index_controller") !=
                           m_suggestedBindings.cend()) {
                    actualInteractionProfile = "/interaction_profiles/valve/index_controller";
                } else if (m_suggestedBindings.find("/interaction_profiles/htc/vive_controller") !=
                           m_suggestedBindings.cend()) {
                    actualInteractionProfile = "/interaction_profiles/htc/vive_controller";
                } else if (m_suggestedBindings.find("/interaction_profiles/khr/simple_controller") !=
                           m_suggestedBindings.cend()) {
                    actualInteractionProfile = "/interaction_profiles/khr/simple_controller";
                }
                if (!actualInteractionProfile.empty()) {
                    bindings = m_suggestedBindings.find(actualInteractionProfile);
                }
            }
            // Map all possible actions sources for this controller.
            const auto mappingIt =
                m_controllerMappingTable.find(std::make_pair(actualInteractionProfile, preferredInteractionProfile));
            if (bindings != m_suggestedBindings.cend() && mappingIt == m_controllerMappingTable.cend()) {
                ErrorLog("No mapping from %s to %s\n",
                         actualInteractionProfile.c_str(),
                         preferredInteractionProfile.c_str());
            } else if (bindings != m_suggestedBindings.cend()) {
                const auto& mapping = mappingIt->second;
                for (const auto& binding : bindings->second) {
                    if (!m_actions.count(binding.action)) {
                        continue;
                    }
                    const auto& sourcePath = getXrPath(binding.binding);
                    if (getActionSide(sourcePath) != side) {
                        continue;
                    }
                    Action& xrAction = *(Action*)binding.action;
                    // Map to the input state.
                    ActionSource newSource{};
                    if (mapping(xrAction, binding.binding, newSource)) {
                        // Avoid duplicates.
                        bool duplicated = false;
                        for (const auto& source : xrAction.actionSources) {
                            if (source.second.realPath == newSource.realPath) {
                                duplicated = true;
                                break;
                            }
                        }
                        if (!duplicated) {
                            // Relocate the pointers to the copy of the input state within the actionset.
                            const ActionSet& xrActionSet = *(ActionSet*)xrAction.actionSet;
                            const auto relocatePointer = [&](void* pointer) {
                                if (!pointer) {
                                    return (uint8_t*)nullptr;
                                }
                                uint8_t* p = (uint8_t*)pointer;
                                uint8_t* oldBase = (uint8_t*)&m_cachedInputState;
                                uint8_t* newBase = (uint8_t*)&xrActionSet.cachedInputState;
                                return newBase + (p - oldBase);
                            };
                            newSource.buttonMap = (uint32_t*)relocatePointer((void*)newSource.buttonMap);
                            newSource.floatValue = (float*)relocatePointer((void*)newSource.floatValue);
                            newSource.vector2fValue = (XrVector2f*)relocatePointer((void*)newSource.vector2fValue);
                            xrAction.actionSources.insert_or_assign(sourcePath, std::move(newSource));
                        }
                    }
                }
            }
        }
        const auto prevInterationProfile = m_currentInteractionProfile[side];
        if (!actualInteractionProfile.empty()) {
            Log("Using interaction profile: %s (%s)\n", actualInteractionProfile.c_str(), side == 0 ? "Left" : "Right");
            m_currentInteractionProfile[side] = stringToPath(actualInteractionProfile.c_str());
        } else {
            m_currentInteractionProfile[side] = XR_NULL_PATH;
        }
        m_currentInteractionProfileDirty =
            m_currentInteractionProfileDirty ||
            (m_currentInteractionProfile[side] != prevInterationProfile && !m_attachedActionSets.empty());
    }

    std::string OpenXrRuntime::getXrPath(XrPath path) const {
        if (path == XR_NULL_PATH) {
            return "";
        }
        const auto it = m_strings.find(path);
        if (it == m_strings.cend()) {
            return "<unknown>";
        }
        return it->second;
    }

    XrPath OpenXrRuntime::stringToPath(const std::string& path, bool validate) {
        for (auto entry : m_strings) {
            if (entry.second == path) {
                return entry.first;
            }
        }
        if (path.length() >= XR_MAX_PATH_LENGTH || !validatePath(path)) {
            return XR_NULL_PATH;
        }
        m_stringIndex++;
        m_strings.insert_or_assign(m_stringIndex, path);
        return (XrPath)m_stringIndex;
    }

    int OpenXrRuntime::getActionSide(const std::string& fullPath, bool allowExtraPaths) const {
        if (startsWith(fullPath, "/user/hand/left")) {
            return xr::Side::Left;
        } else if (startsWith(fullPath, "/user/hand/right")) {
            return xr::Side::Right;
        } else if (allowExtraPaths && (startsWith(fullPath, "/user/head") || startsWith(fullPath, "/user/gamepad") ||
                                       startsWith(fullPath, "/user/eyes_ext"))) {
            return xr::Side::Count;
        }
        return -1;
    }

} // namespace newlink_openxr
