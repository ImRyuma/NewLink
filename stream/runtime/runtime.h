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

#pragma once

#include "framework/dispatch.gen.h"

#include "compositor.h"
#include "gpu_pacer.h"
#include "server_link.h"
#include "utils.h"

namespace newlink_openxr {

    using namespace newlink_openxr::utils;

    extern const std::string RuntimePrettyName;

    // This class implements all APIs that the runtime supports.
    class OpenXrRuntime : public OpenXrApi {
      public:
        OpenXrRuntime();
        ~OpenXrRuntime();

        XrResult xrGetInstanceProcAddr(XrInstance instance, const char* name, PFN_xrVoidFunction* function);

        XrResult xrEnumerateInstanceExtensionProperties(const char* layerName,
                                                        uint32_t propertyCapacityInput,
                                                        uint32_t* propertyCountOutput,
                                                        XrExtensionProperties* properties) override;
        XrResult xrCreateInstance(const XrInstanceCreateInfo* createInfo, XrInstance* instance) override;
        XrResult xrDestroyInstance(XrInstance instance) override;
        XrResult xrGetInstanceProperties(XrInstance instance,
                                         XrInstanceProperties* instanceProperties,
                                         void* returnAddress) override;
        XrResult xrPollEvent(XrInstance instance, XrEventDataBuffer* eventData) override;
        XrResult xrResultToString(XrInstance instance, XrResult value, char buffer[XR_MAX_RESULT_STRING_SIZE]) override;
        XrResult xrStructureTypeToString(XrInstance instance,
                                         XrStructureType value,
                                         char buffer[XR_MAX_STRUCTURE_NAME_SIZE]) override;
        XrResult xrGetSystem(XrInstance instance, const XrSystemGetInfo* getInfo, XrSystemId* systemId) override;
        XrResult xrGetSystemProperties(XrInstance instance,
                                       XrSystemId systemId,
                                       XrSystemProperties* properties) override;
        XrResult xrEnumerateEnvironmentBlendModes(XrInstance instance,
                                                  XrSystemId systemId,
                                                  XrViewConfigurationType viewConfigurationType,
                                                  uint32_t environmentBlendModeCapacityInput,
                                                  uint32_t* environmentBlendModeCountOutput,
                                                  XrEnvironmentBlendMode* environmentBlendModes) override;
        XrResult xrCreateSession(XrInstance instance,
                                 const XrSessionCreateInfo* createInfo,
                                 XrSession* session) override;
        XrResult xrDestroySession(XrSession session) override;
        XrResult xrEnumerateReferenceSpaces(XrSession session,
                                            uint32_t spaceCapacityInput,
                                            uint32_t* spaceCountOutput,
                                            XrReferenceSpaceType* spaces) override;
        XrResult xrCreateReferenceSpace(XrSession session,
                                        const XrReferenceSpaceCreateInfo* createInfo,
                                        XrSpace* space) override;
        XrResult xrGetReferenceSpaceBoundsRect(XrSession session,
                                               XrReferenceSpaceType referenceSpaceType,
                                               XrExtent2Df* bounds) override;
        XrResult xrCreateActionSpace(XrSession session,
                                     const XrActionSpaceCreateInfo* createInfo,
                                     XrSpace* space) override;
        XrResult xrLocateSpace(XrSpace space, XrSpace baseSpace, XrTime time, XrSpaceLocation* location) override;
        XrResult xrLocateSpacesKHR(XrSession session,
                                   const XrSpacesLocateInfoKHR* locateInfo,
                                   XrSpaceLocationsKHR* spaceLocations) override;
        XrResult xrLocateSpaces(XrSession session,
                                const XrSpacesLocateInfo* locateInfo,
                                XrSpaceLocations* spaceLocations) override;
        XrResult xrDestroySpace(XrSpace space) override;
        XrResult xrEnumerateViewConfigurations(XrInstance instance,
                                               XrSystemId systemId,
                                               uint32_t viewConfigurationTypeCapacityInput,
                                               uint32_t* viewConfigurationTypeCountOutput,
                                               XrViewConfigurationType* viewConfigurationTypes) override;
        XrResult xrGetViewConfigurationProperties(XrInstance instance,
                                                  XrSystemId systemId,
                                                  XrViewConfigurationType viewConfigurationType,
                                                  XrViewConfigurationProperties* configurationProperties) override;
        XrResult xrEnumerateViewConfigurationViews(XrInstance instance,
                                                   XrSystemId systemId,
                                                   XrViewConfigurationType viewConfigurationType,
                                                   uint32_t viewCapacityInput,
                                                   uint32_t* viewCountOutput,
                                                   XrViewConfigurationView* views) override;
        XrResult xrEnumerateSwapchainFormats(XrSession session,
                                             uint32_t formatCapacityInput,
                                             uint32_t* formatCountOutput,
                                             int64_t* formats) override;
        XrResult xrCreateSwapchain(XrSession session,
                                   const XrSwapchainCreateInfo* createInfo,
                                   XrSwapchain* swapchain) override;
        XrResult xrDestroySwapchain(XrSwapchain swapchain) override;
        XrResult xrEnumerateSwapchainImages(XrSwapchain swapchain,
                                            uint32_t imageCapacityInput,
                                            uint32_t* imageCountOutput,
                                            XrSwapchainImageBaseHeader* images) override;
        XrResult xrAcquireSwapchainImage(XrSwapchain swapchain,
                                         const XrSwapchainImageAcquireInfo* acquireInfo,
                                         uint32_t* index) override;
        XrResult xrWaitSwapchainImage(XrSwapchain swapchain, const XrSwapchainImageWaitInfo* waitInfo) override;
        XrResult xrReleaseSwapchainImage(XrSwapchain swapchain,
                                         const XrSwapchainImageReleaseInfo* releaseInfo) override;
        XrResult xrBeginSession(XrSession session, const XrSessionBeginInfo* beginInfo) override;
        XrResult xrEndSession(XrSession session) override;
        XrResult xrRequestExitSession(XrSession session) override;
        XrResult xrGetVisibilityMaskKHR(XrSession session,
                                        XrViewConfigurationType viewConfigurationType,
                                        uint32_t viewIndex,
                                        XrVisibilityMaskTypeKHR visibilityMaskType,
                                        XrVisibilityMaskKHR* visibilityMask) override;
        XrResult xrWaitFrame(XrSession session,
                             const XrFrameWaitInfo* frameWaitInfo,
                             XrFrameState* frameState) override;
        XrResult xrBeginFrame(XrSession session, const XrFrameBeginInfo* frameBeginInfo) override;
        XrResult xrEndFrame(XrSession session, const XrFrameEndInfo* frameEndInfo) override;
        XrResult xrLocateViews(XrSession session,
                               const XrViewLocateInfo* viewLocateInfo,
                               XrViewState* viewState,
                               uint32_t viewCapacityInput,
                               uint32_t* viewCountOutput,
                               XrView* views) override;
        XrResult xrStringToPath(XrInstance instance, const char* pathString, XrPath* path) override;
        XrResult xrPathToString(XrInstance instance,
                                XrPath path,
                                uint32_t bufferCapacityInput,
                                uint32_t* bufferCountOutput,
                                char* buffer) override;
        XrResult xrCreateActionSet(XrInstance instance,
                                   const XrActionSetCreateInfo* createInfo,
                                   XrActionSet* actionSet) override;
        XrResult xrDestroyActionSet(XrActionSet actionSet) override;
        XrResult xrCreateAction(XrActionSet actionSet, const XrActionCreateInfo* createInfo, XrAction* action) override;
        XrResult xrDestroyAction(XrAction action) override;
        XrResult xrSuggestInteractionProfileBindings(
            XrInstance instance, const XrInteractionProfileSuggestedBinding* suggestedBindings) override;
        XrResult xrAttachSessionActionSets(XrSession session, const XrSessionActionSetsAttachInfo* attachInfo) override;
        XrResult xrGetCurrentInteractionProfile(XrSession session,
                                                XrPath topLevelUserPath,
                                                XrInteractionProfileState* interactionProfile) override;
        XrResult xrGetActionStateBoolean(XrSession session,
                                         const XrActionStateGetInfo* getInfo,
                                         XrActionStateBoolean* state) override;
        XrResult xrGetActionStateFloat(XrSession session,
                                       const XrActionStateGetInfo* getInfo,
                                       XrActionStateFloat* state) override;
        XrResult xrGetActionStateVector2f(XrSession session,
                                          const XrActionStateGetInfo* getInfo,
                                          XrActionStateVector2f* state) override;
        XrResult xrGetActionStatePose(XrSession session,
                                      const XrActionStateGetInfo* getInfo,
                                      XrActionStatePose* state) override;
        XrResult xrSyncActions(XrSession session, const XrActionsSyncInfo* syncInfo) override;
        XrResult xrEnumerateBoundSourcesForAction(XrSession session,
                                                  const XrBoundSourcesForActionEnumerateInfo* enumerateInfo,
                                                  uint32_t sourceCapacityInput,
                                                  uint32_t* sourceCountOutput,
                                                  XrPath* sources) override;
        XrResult xrGetInputSourceLocalizedName(XrSession session,
                                               const XrInputSourceLocalizedNameGetInfo* getInfo,
                                               uint32_t bufferCapacityInput,
                                               uint32_t* bufferCountOutput,
                                               char* buffer) override;
        XrResult xrApplyHapticFeedback(XrSession session,
                                       const XrHapticActionInfo* hapticActionInfo,
                                       const XrHapticBaseHeader* hapticFeedback) override;
        XrResult xrStopHapticFeedback(XrSession session, const XrHapticActionInfo* hapticActionInfo) override;
        XrResult xrGetD3D11GraphicsRequirementsKHR(XrInstance instance,
                                                   XrSystemId systemId,
                                                   XrGraphicsRequirementsD3D11KHR* graphicsRequirements) override;
        XrResult xrGetD3D12GraphicsRequirementsKHR(XrInstance instance,
                                                   XrSystemId systemId,
                                                   XrGraphicsRequirementsD3D12KHR* graphicsRequirements) override;
        XrResult xrGetVulkanInstanceExtensionsKHR(XrInstance instance,
                                                  XrSystemId systemId,
                                                  uint32_t bufferCapacityInput,
                                                  uint32_t* bufferCountOutput,
                                                  char* buffer) override;
        XrResult xrGetVulkanDeviceExtensionsKHR(XrInstance instance,
                                                XrSystemId systemId,
                                                uint32_t bufferCapacityInput,
                                                uint32_t* bufferCountOutput,
                                                char* buffer) override;
        XrResult xrGetVulkanGraphicsDeviceKHR(XrInstance instance,
                                              XrSystemId systemId,
                                              VkInstance vkInstance,
                                              VkPhysicalDevice* vkPhysicalDevice) override;
        XrResult xrGetVulkanGraphicsRequirementsKHR(XrInstance instance,
                                                    XrSystemId systemId,
                                                    XrGraphicsRequirementsVulkanKHR* graphicsRequirements) override;
        XrResult xrCreateVulkanInstanceKHR(XrInstance instance,
                                           const XrVulkanInstanceCreateInfoKHR* createInfo,
                                           VkInstance* vulkanInstance,
                                           VkResult* vulkanResult) override;
        XrResult xrCreateVulkanDeviceKHR(XrInstance instance,
                                         const XrVulkanDeviceCreateInfoKHR* createInfo,
                                         VkDevice* vulkanDevice,
                                         VkResult* vulkanResult) override;
        XrResult xrGetVulkanGraphicsDevice2KHR(XrInstance instance,
                                               const XrVulkanGraphicsDeviceGetInfoKHR* getInfo,
                                               VkPhysicalDevice* vulkanPhysicalDevice) override;
        XrResult xrGetVulkanGraphicsRequirements2KHR(XrInstance instance,
                                                     XrSystemId systemId,
                                                     XrGraphicsRequirementsVulkanKHR* graphicsRequirements) override;
        XrResult xrGetOpenGLGraphicsRequirementsKHR(XrInstance instance,
                                                    XrSystemId systemId,
                                                    XrGraphicsRequirementsOpenGLKHR* graphicsRequirements) override;
        XrResult xrCreateHandTrackerEXT(XrSession session,
                                        const XrHandTrackerCreateInfoEXT* createInfo,
                                        XrHandTrackerEXT* handTracker) override;
        XrResult xrDestroyHandTrackerEXT(XrHandTrackerEXT handTracker) override;
        XrResult xrLocateHandJointsEXT(XrHandTrackerEXT handTracker,
                                       const XrHandJointsLocateInfoEXT* locateInfo,
                                       XrHandJointLocationsEXT* locations) override;
        XrResult xrEnumerateDisplayRefreshRatesFB(XrSession session,
                                                  uint32_t displayRefreshRateCapacityInput,
                                                  uint32_t* displayRefreshRateCountOutput,
                                                  float* displayRefreshRates) override;
        XrResult xrGetDisplayRefreshRateFB(XrSession session, float* displayRefreshRate) override;
        XrResult xrRequestDisplayRefreshRateFB(XrSession session, float displayRefreshRate) override;
        XrResult xrConvertWin32PerformanceCounterToTimeKHR(XrInstance instance,
                                                           const LARGE_INTEGER* performanceCounter,
                                                           XrTime* time) override;
        XrResult xrConvertTimeToWin32PerformanceCounterKHR(XrInstance instance,
                                                           XrTime time,
                                                           LARGE_INTEGER* performanceCounter) override;
        XrResult xrConvertTimespecTimeToTimeKHR(XrInstance instance,
                                                const struct timespec* timespecTime,
                                                XrTime* time) override;
        XrResult xrConvertTimeToTimespecTimeKHR(XrInstance instance,
                                                XrTime time,
                                                struct timespec* timespecTime) override;

      private:
        struct Extension {
            const char* extensionName;
            uint32_t extensionVersion;
        };

        // NewLink: swapchain images are shared textures on the runtime's own D3D11 device (the submission device),
        // imported into the application's graphics API. At xrEndFrame(), the compositor draws the layers from them into
        // the server link's eye pictures.
        struct Swapchain {
            std::vector<ComPtr<ID3D11Texture2D>> images;          // on the submission device
            std::vector<ComPtr<ID3D11ShaderResourceView>> srvs;   // colour swapchains, one per image
            ComPtr<ID3D11Texture2D> resolved;                     // MSAA swapchains: the resolved picture
            ComPtr<ID3D11ShaderResourceView> resolvedSrv;
            DXGI_FORMAT dxgiFormat{DXGI_FORMAT_UNKNOWN};
            uint32_t imageCount{0};

            // The same images as the application sees them.
            std::vector<ComPtr<ID3D11Texture2D>> d3d11Images;
            std::vector<ComPtr<ID3D12Resource>> d3d12Images;
            std::vector<VkDeviceMemory> vkDeviceMemory;
            std::vector<VkImage> vkImages;
            std::vector<GLuint> glMemory;
            std::vector<GLuint> glImages;

            // The last manipulated swapchain image index.
            std::deque<int> acquiredIndices;
            int lastWaitedIndex{-1};
            int lastReleasedIndex{-1};
            uint32_t nextIndex{0};

            // Whether a static image swapchain has been acquired at least once.
            bool frozen{false};

            // Information recorded at creation.
            XrSwapchainCreateInfo xrDesc;
        };

        struct Space {
            // Information recorded at creation.
            XrReferenceSpaceType referenceType;
            XrAction action{XR_NULL_HANDLE};
            XrPath subActionPath{XR_NULL_PATH};
            XrPosef poseInSpace;
        };

        enum class ActionSourceIndex {
            Invalid = 0,
            X,
            XTouch,
            Y,
            YTouch,
            Menu,
            A,
            ATouch,
            B,
            BTouch,
            System,
            Squeeze,
            Trigger,
            TriggerTouch,
            Thumbstick,
            ThumbstickXY,
            ThumbstickX,
            ThumbstickY,
            ThumbstickTouch,
            ThumbrestTouch,
            ThumbrestForce,
            StylusForce,
            TriggerForce,
            TriggerCurl,
            TriggerSlide,
            Grip,
            Aim,

            Count
        };

        // NewLink: the controller state as the actions see it, filled from the headset's tracking sample (replaces
        // LibOVR's ovrInputState). Buttons and touches use the same bits.
        enum InputBit : uint32_t {
            Input_A = 1u << 0,
            Input_B = 1u << 1,
            Input_X = 1u << 2,
            Input_Y = 1u << 3,
            Input_Menu = 1u << 4,   // left controller
            Input_System = 1u << 5, // right controller
            Input_LThumb = 1u << 6,
            Input_RThumb = 1u << 7,
            Input_LIndexTrigger = 1u << 8,
            Input_RIndexTrigger = 1u << 9,
            Input_LThumbRest = 1u << 10,
            Input_RThumbRest = 1u << 11,
        };

        struct InputState {
            XrTime time{0};
            uint32_t buttons{0};
            uint32_t touches{0};
            float trigger[xr::Side::Count]{};
            float squeeze[xr::Side::Count]{};
            // Touch Pro and Touch Plus (nlp::ExtraHand).
            float thumbrestForce[xr::Side::Count]{};
            float stylusForce[xr::Side::Count]{};
            float triggerForce[xr::Side::Count]{};
            float triggerCurl[xr::Side::Count]{};
            float triggerSlide[xr::Side::Count]{};
            XrVector2f thumbstick[xr::Side::Count]{};
        };

        struct ActionSource {
            const float* floatValue{nullptr};

            const XrVector2f* vector2fValue{nullptr};
            int vector2fIndex{-1};

            const uint32_t* buttonMap{nullptr};
            uint32_t buttonType{0};

            ActionSourceIndex sourceIndex = ActionSourceIndex::Invalid;
            std::string realPath;
        };

        struct ActionSet {
            std::string name;
            std::string localizedName;
            uint32_t priority;
            uint32_t effectivePriority;

            std::set<XrPath> subactionPaths;

            // A copy of the input state. This is to handle when xrSyncActions() does not update all actionsets at once.
            InputState cachedInputState;
            uint64_t generation;
        };

        struct Action {
            XrActionType type;
            std::string name;
            std::string localizedName;

            XrActionSet actionSet{XR_NULL_HANDLE};
            uint64_t lastChangedGeneration[xr::Side::Count]{0, 0};

            float lastFloatValue[xr::Side::Count]{0.f, 0.f};
            XrTime lastFloatValueChangedTime[xr::Side::Count]{0, 0};

            XrVector2f lastVector2fValue[xr::Side::Count]{{0.f, 0.f}, {0.f, 0.f}};
            XrTime lastVector2fValueChangedTime[xr::Side::Count]{0, 0};

            bool lastBoolValue[xr::Side::Count]{false, false};
            XrTime lastBoolValueChangedTime[xr::Side::Count]{0, 0};

            std::set<XrPath> subactionPaths;
            std::map<std::string, ActionSource> actionSources;
        };

        struct HandTracker {
            XrHandEXT hand;
        };

        // NewLink: a head pose handed out to the application, and the time the headset gave with it.
        struct ViewSample {
            XrPosef pose;
            int64_t poseTime;
        };

        // instance.cpp
        void initializeExtensionsTable();
        XrTime nowXrTime() const;

        // system.cpp
        bool ensureServer();

        // session.cpp
        void updateSessionState(bool forceSendEvent = false);
        void cleanupGraphics();

        // action.cpp
        void rebindControllerActions(int side);
        std::string getXrPath(XrPath path) const;
        XrPath stringToPath(const std::string& path, bool validate = false);
        int getActionSide(const std::string& fullPath, bool allowExtraPaths = false) const;

        // mappings.cpp
        void initializeRemappingTables();
        bool mapPathToTouchControllerInputState(const Action& xrAction,
                                                const std::string& path,
                                                ActionSource& source) const;
        std::string getTouchControllerLocalizedSourceName(const std::string& path) const;
        const char* mapTouchExtraInput(const std::string& path, ActionSource* source) const;
        std::optional<std::string> remapSimpleControllerToTouchController(const std::string& path) const;
        std::optional<std::string> remapMicrosoftMotionControllerToTouchController(const std::string& path) const;
        std::optional<std::string> remapViveControllerToTouchController(const std::string& path) const;
        std::optional<std::string> remapIndexControllerToTouchController(const std::string& path) const;

        // space.cpp
        XrResult xrLocateSpacesCommon(XrSession session,
                                      const XrSpacesLocateInfoKHR* locateInfo,
                                      XrSpaceLocationsKHR* spaceLocations);
        XrSpaceLocationFlags locateSpace(const Space& xrSpace,
                                         const Space& xrBaseSpace,
                                         XrTime time,
                                         XrPosef& pose,
                                         XrSpaceVelocity* velocity = nullptr) const;
        XrSpaceLocationFlags
        locateSpaceToOrigin(const Space& xrSpace, XrTime time, XrPosef& pose, XrSpaceVelocity* velocity) const;
        XrSpaceLocationFlags getHmdPose(XrTime time, XrPosef& pose, XrSpaceVelocity* velocity) const;
        XrSpaceLocationFlags
        getControllerPose(int side, bool aim, XrTime time, XrPosef& pose, XrSpaceVelocity* velocity) const;

        // tracking.cpp
        XrSpaceLocationFlags getEyeGazePose(XrTime time, XrPosef& pose) const;
        bool isActionEyeTracker(const std::string& fullPath) const;

        // frame.cpp
        XrResult validateLayer(const XrCompositionLayerBaseHeader* layer);
        void composeFrame(const XrFrameEndInfo& frameEndInfo);
        void startGpuWatch();
        void stopGpuWatch();
        void gpuWatchLoop();
        void waitForGpu(std::unique_lock<std::mutex>& lock);
        bool getLayerSource(const XrSwapchainSubImage& subImage, Compositor::Source& source);

        // d3d11_native.cpp: the submission device, and Direct3D 11 applications.
        void initializeSubmissionDevice(const char* appGraphicsApi);
        void cleanupSubmissionDevice();
        bool requireNTHandleSharing() const;
        std::vector<HANDLE> getSwapchainImages(Swapchain& xrSwapchain);
        void waitOnSubmissionDevice();
        void serializeAppFrame();
        void flushAppQueue();
        XrResult initializeD3D11(const XrGraphicsBindingD3D11KHR& d3dBindings);
        void cleanupD3D11();
        bool isD3D11Session() const;
        XrResult getSwapchainImagesD3D11(Swapchain& xrSwapchain, XrSwapchainImageD3D11KHR* d3d11Images, uint32_t count);
        void serializeD3D11Frame();

        // d3d12_interop.cpp
        XrResult initializeD3D12(const XrGraphicsBindingD3D12KHR& d3dBindings);
        void cleanupD3D12();
        bool isD3D12Session() const;
        XrResult getSwapchainImagesD3D12(Swapchain& xrSwapchain, XrSwapchainImageD3D12KHR* d3d12Images, uint32_t count);
        void flushD3D12CommandQueue();
        void serializeD3D12Frame();

        // vulkan_interop.cpp
        XrResult initializeVulkan(const XrGraphicsBindingVulkanKHR& vkBindings);
        void initializeVulkanDispatch(VkInstance instance);
        PFN_vkGetInstanceProcAddr getVulkanLoader();
        void cleanupVulkan();
        bool isVulkanSession() const;
        XrResult getSwapchainImagesVulkan(Swapchain& xrSwapchain, XrSwapchainImageVulkanKHR* vkImages, uint32_t count);
        void cleanupSwapchainImagesVulkan(Swapchain& xrSwapchain);
        void flushVulkanCommandQueue();
        void serializeVulkanFrame();

        // opengl_interop.cpp
        XrResult initializeOpenGL(const XrGraphicsBindingOpenGLWin32KHR& glBindings);
        void initializeOpenGLDispatch();
        void cleanupOpenGL();
        bool isOpenGLSession() const;
        XrResult getSwapchainImagesOpenGL(Swapchain& xrSwapchain, XrSwapchainImageOpenGLKHR* glImages, uint32_t count);
        void cleanupSwapchainImagesOpenGL(Swapchain& xrSwapchain);
        void flushOpenGLContext();
        void serializeOpenGLFrame();

        // Instance & server state.
        uint32_t m_apiMinor{0};
        bool m_instanceCreated{false};
        bool m_systemCreated{false};
        std::vector<Extension> m_extensionsTable;
        bool m_graphicsRequirementQueried{false};
        ServerLink m_server;
        nlr::Headset m_headset{};
        LUID m_adapterLuid{};
        float m_displayRefreshRate{0};
        XrFovf m_cachedEyeFov[xr::StereoView::Count]{};
        XrPosef m_cachedEyeOffset[xr::StereoView::Count]{};
        // NewLink: LOCAL's origin in the stage, from the first valid head pose: where the head was, facing where it
        // looked (yaw only). LOCAL_FLOOR is the same on the floor.
        mutable std::optional<XrPosef> m_localOrigin;
        mutable std::mutex m_localOriginMutex;
        // Recentering, asked from the headset's menu (see xrWaitFrame).
        mutable std::atomic<bool> m_recenterRequested{false};
        std::atomic<bool> m_recenterEventPending{false};
        int m_recenterBit{-1};   // nlp::kHeadRecenter as last seen, -1: not seen yet
        LARGE_INTEGER m_qpcFrequency{};
        XrPath m_stringIndex{0};
        using MappingFunction = std::function<bool(const Action&, XrPath, ActionSource&)>;
        using CheckValidPathFunction = std::function<bool(const std::string&)>;
        std::map<std::pair<std::string, std::string>, MappingFunction> m_controllerMappingTable;
        std::map<std::string, CheckValidPathFunction> m_controllerValidPathsTable;
        bool m_loggedResolution{false};
        std::string m_applicationName;
        std::string m_exeName;
        bool m_isOculusXrPlugin{false};
        bool m_isConformanceTest{false};

        // Session state.
        bool m_sessionCreated{false};
        XrSessionState m_sessionState{XR_SESSION_STATE_UNKNOWN};
        std::deque<std::pair<XrSessionState, XrTime>> m_sessionEventQueue;   // protected by m_sessionStateMutex
        std::mutex m_sessionStateMutex;
        bool m_isVisible{false};
        bool m_sessionBegun{false};
        bool m_sessionLossPending{false};
        bool m_sessionStopping{false};
        bool m_sessionExiting{false};
        std::shared_mutex m_actionsAndSpacesMutex;
        std::map<XrPath, std::string> m_strings; // protected by actionsAndSpacesMutex
        std::set<XrActionSet> m_actionSets;
        std::set<XrActionSet> m_attachedActionSets;
        std::set<XrAction> m_actions;
        std::set<XrAction> m_actionsForCleanup;
        std::set<XrSpace> m_spaces;
        Space* m_originSpace{nullptr};
        Space* m_viewSpace{nullptr};
        std::map<std::string, std::vector<XrActionSuggestedBinding>> m_suggestedBindings;
        bool m_isControllerActive[xr::Side::Count]{false, false};
        std::string m_cachedControllerType[xr::Side::Count];
        std::string m_localizedControllerType[xr::Side::Count];
        XrPath m_currentInteractionProfile[xr::Side::Count]{XR_NULL_PATH, XR_NULL_PATH};
        bool m_currentInteractionProfileDirty{false};
        bool m_hasEyeTrackerBindings{false};
        std::set<XrHandTrackerEXT> m_handTrackers;
        uint32_t m_wantedTracking{0};   // nlp::TrackingFlags asked from the server

        // Swapchains and other graphics stuff.
        std::mutex m_swapchainsMutex;
        std::set<XrSwapchain> m_swapchains;
        // The runtime's own device: swapchain images, composition, eye pictures.
        ComPtr<ID3D11Device5> m_submissionDevice;
        ComPtr<ID3D11DeviceContext4> m_submissionContext;
        ComPtr<ID3D11Fence> m_submissionFence;   // shared with the application's API, see serializeAppFrame()
        UINT64 m_fenceValue{0};
        UINT m_gpuVendor{0};
        Compositor m_compositor;
        // Direct3D 11 applications.
        ComPtr<ID3D11Device5> m_d3d11Device;
        ComPtr<ID3D11DeviceContext4> m_d3d11Context;
        ComPtr<ID3D11Fence> m_d3d11Fence;
        // Direct3D 12 applications.
        ComPtr<ID3D12Device> m_d3d12Device;
        ComPtr<ID3D12CommandQueue> m_d3d12CommandQueue;
        ComPtr<ID3D12CommandAllocator> m_d3d12CommandAllocator;
        ComPtr<ID3D12GraphicsCommandList> m_d3d12CommandList;
        ComPtr<ID3D12Fence> m_d3d12Fence;
        // Vulkan applications.
        HMODULE m_vulkanLoader{nullptr};
        VkInstance m_vkBootstrapInstance{VK_NULL_HANDLE};
        VkPhysicalDevice m_vkBootstrapPhysicalDevice{VK_NULL_HANDLE};
        VkInstance m_vkInstance{VK_NULL_HANDLE};
        VkDevice m_vkDevice{VK_NULL_HANDLE};
        VkCommandPool m_vkCmdPool{VK_NULL_HANDLE};
        VkCommandBuffer m_vkCmdBuffer{VK_NULL_HANDLE};
        VulkanDispatch m_vkDispatch;
        std::optional<VkAllocationCallbacks> m_vkAllocator;
        VkPhysicalDevice m_vkPhysicalDevice{VK_NULL_HANDLE};
        VkPhysicalDeviceMemoryProperties m_vkMemoryProperties{};
        VkQueue m_vkQueue{VK_NULL_HANDLE};
        VkSemaphore m_vkTimelineSemaphore{VK_NULL_HANDLE};
        VkFence m_vkFenceForFlush{VK_NULL_HANDLE};
        // OpenGL applications.
        GlContext m_glContext{};
        GlDispatch m_glDispatch;
        GLuint m_glSemaphore{0};
        HANDLE m_glFenceHandle{nullptr};   // kept open for the session (AMD drivers need it, per VDXR)

        // Frame state.
        std::mutex m_frameMutex;
        std::condition_variable m_frameCondVar;
        uint64_t m_frameWaited{0};
        uint64_t m_frameBegun{0};
        uint64_t m_frameCompleted{0};
        // NewLink: the frames the GPU has not finished, and the thread that waits for it to.
        struct GpuFrame {
            UINT64 fenceValue;   // m_gpuFence reaches it when the frame is finished
            uint64_t picture;    // to ServerLink::Announce() then, 0: none
        };
        std::deque<GpuFrame> m_gpuFrames;   // protected by m_frameMutex
        GpuPacer m_gpuPacer;                // protected by m_frameMutex
        ComPtr<ID3D11Fence> m_gpuFence;
        UINT64 m_gpuFenceValue{0};
        std::thread m_gpuWatch;
        std::atomic<bool> m_gpuWatchStop{false};
        HANDLE m_gpuSubmitted{nullptr}, m_gpuReached{nullptr}, m_gpuFinished{nullptr}, m_gpuTimer{nullptr};
        InputState m_cachedInputState;
        std::set<XrActionSet> m_activeActionSets;
        uint32_t m_actionSourcePriority[(size_t)ActionSourceIndex::Count]{};
        XrTime m_lastPredictedDisplayTime{0};
        mutable std::mutex m_viewSamplesMutex;
        mutable std::deque<ViewSample> m_viewSamples;
        mutable std::optional<XrPosef> m_lastValidHmdPose;
        mutable std::optional<XrPosef> m_lastValidControllerPose[xr::Side::Count];
        uint64_t m_submittedFrames{0};
        uint64_t m_droppedFrames{0};
    };

    // Singleton accessor.
    OpenXrApi* GetInstance();

    // A function to reset (delete) the singleton.
    void ResetInstance();

    extern std::filesystem::path dllHome;
    extern std::filesystem::path programData;

} // namespace newlink_openxr
