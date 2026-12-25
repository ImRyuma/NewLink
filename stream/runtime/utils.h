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

#include "pch.h"

namespace xr {
    static inline std::string ToString(XrVersion version) {
        char buf[48];
        snprintf(buf,
                 sizeof(buf),
                 "%u.%u.%u",
                 XR_VERSION_MAJOR(version),
                 XR_VERSION_MINOR(version),
                 XR_VERSION_PATCH(version));
        return buf;
    }

    namespace math::Pose {
        static inline bool Equals(const XrPosef& a, const XrPosef& b) {
            return std::abs(b.position.x - a.position.x) < 0.00001f &&
                   std::abs(b.position.y - a.position.y) < 0.00001f &&
                   std::abs(b.position.z - a.position.z) < 0.00001f &&
                   std::abs(b.orientation.x - a.orientation.x) < 0.00001f &&
                   std::abs(b.orientation.y - a.orientation.y) < 0.00001f &&
                   std::abs(b.orientation.z - a.orientation.z) < 0.00001f &&
                   std::abs(b.orientation.w - a.orientation.w) < 0.00001f;
        }
    } // namespace math::Pose
} // namespace xr

#define CHECK_VKCMD(cmd) newlink_openxr::utils::checkVkResult(cmd, #cmd, FILE_AND_LINE)

namespace newlink_openxr::utils {

    inline VkResult checkVkResult(VkResult result, const char* originator, const char* sourceLocation) {
        if (result < VK_SUCCESS) {
            xr::detail::_Throw(xr::detail::_Fmt("VkResult failure [%d]", result), originator, sourceLocation);
        }
        return result;
    }

    // https://github.com/sebbbi/OpenXR-Toolkit/blob/main/XR_APILAYER_NOVENDOR_toolkit/utils.h
    static void InitializeHighPrecisionTimer() {
        // NewLink: timeBeginPeriod instead of the undocumented NtSetTimerResolution.
        timeBeginPeriod(1);

        PROCESS_POWER_THROTTLING_STATE PowerThrottling{};
        PowerThrottling.Version = PROCESS_POWER_THROTTLING_CURRENT_VERSION;
        PowerThrottling.ControlMask = PROCESS_POWER_THROTTLING_EXECUTION_SPEED;
        PowerThrottling.StateMask = 0;
        SetProcessInformation(GetCurrentProcess(), ProcessPowerThrottling, &PowerThrottling, sizeof(PowerThrottling));
    }

    // NewLink: the colour formats the compositor (compositor.cpp) can read. As OpenXR has it, every one holds linear
    // colour (UNORM included); the compositor encodes it to the gamma-encoded picture the server streams.
    static bool isColorFormat(DXGI_FORMAT format) {
        switch (format) {
        case DXGI_FORMAT_R8G8B8A8_UNORM:
        case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB:
        case DXGI_FORMAT_B8G8R8A8_UNORM:
        case DXGI_FORMAT_B8G8R8A8_UNORM_SRGB:
        case DXGI_FORMAT_B8G8R8X8_UNORM:
        case DXGI_FORMAT_B8G8R8X8_UNORM_SRGB:
        case DXGI_FORMAT_R16G16B16A16_FLOAT:
        case DXGI_FORMAT_R10G10B10A2_UNORM:
        case DXGI_FORMAT_R11G11B10_FLOAT:
            return true;
        default:
            return false;
        }
    }

    static DXGI_FORMAT getTypelessFormat(DXGI_FORMAT format) {
        switch (format) {
        case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB:
        case DXGI_FORMAT_R8G8B8A8_UNORM:
            return DXGI_FORMAT_R8G8B8A8_TYPELESS;
        case DXGI_FORMAT_B8G8R8A8_UNORM_SRGB:
        case DXGI_FORMAT_B8G8R8A8_UNORM:
            return DXGI_FORMAT_B8G8R8A8_TYPELESS;
        case DXGI_FORMAT_B8G8R8X8_UNORM_SRGB:
        case DXGI_FORMAT_B8G8R8X8_UNORM:
            return DXGI_FORMAT_B8G8R8X8_TYPELESS;
        case DXGI_FORMAT_R16G16B16A16_FLOAT:
            return DXGI_FORMAT_R16G16B16A16_TYPELESS;
        case DXGI_FORMAT_R10G10B10A2_UNORM:
            return DXGI_FORMAT_R10G10B10A2_TYPELESS;
        case DXGI_FORMAT_D32_FLOAT:
            return DXGI_FORMAT_R32_TYPELESS;
        case DXGI_FORMAT_D32_FLOAT_S8X24_UINT:
            return DXGI_FORMAT_R32G8X24_TYPELESS;
        case DXGI_FORMAT_D24_UNORM_S8_UINT:
            return DXGI_FORMAT_R24G8_TYPELESS;
        case DXGI_FORMAT_D16_UNORM:
            return DXGI_FORMAT_R16_TYPELESS;
        default:
            return format;
        }
    }

    // The DXGI format of the shared texture behind a Vulkan or OpenGL swapchain image (UNKNOWN: not offered).
    static DXGI_FORMAT vkToDxgiFormat(VkFormat format) {
        switch (format) {
        case VK_FORMAT_R8G8B8A8_UNORM:
            return DXGI_FORMAT_R8G8B8A8_UNORM;
        case VK_FORMAT_R8G8B8A8_SRGB:
            return DXGI_FORMAT_R8G8B8A8_UNORM_SRGB;
        case VK_FORMAT_B8G8R8A8_UNORM:
            return DXGI_FORMAT_B8G8R8A8_UNORM;
        case VK_FORMAT_B8G8R8A8_SRGB:
            return DXGI_FORMAT_B8G8R8A8_UNORM_SRGB;
        case VK_FORMAT_R16G16B16A16_SFLOAT:
            return DXGI_FORMAT_R16G16B16A16_FLOAT;
        case VK_FORMAT_A2B10G10R10_UNORM_PACK32:
            return DXGI_FORMAT_R10G10B10A2_UNORM;
        case VK_FORMAT_D16_UNORM:
            return DXGI_FORMAT_D16_UNORM;
        case VK_FORMAT_D24_UNORM_S8_UINT:
            return DXGI_FORMAT_D24_UNORM_S8_UINT;
        case VK_FORMAT_D32_SFLOAT:
            return DXGI_FORMAT_D32_FLOAT;
        case VK_FORMAT_D32_SFLOAT_S8_UINT:
            return DXGI_FORMAT_D32_FLOAT_S8X24_UINT;
        default:
            return DXGI_FORMAT_UNKNOWN;
        }
    }

    static DXGI_FORMAT glToDxgiFormat(GLenum format) {
        switch (format) {
        case GL_RGBA8:
            return DXGI_FORMAT_R8G8B8A8_UNORM;
        case GL_SRGB8_ALPHA8:
            return DXGI_FORMAT_R8G8B8A8_UNORM_SRGB;
        case GL_RGBA16F:
            return DXGI_FORMAT_R16G16B16A16_FLOAT;
        case GL_RGB10_A2:
            return DXGI_FORMAT_R10G10B10A2_UNORM;
        case GL_DEPTH_COMPONENT16:
            return DXGI_FORMAT_D16_UNORM;
        case GL_DEPTH24_STENCIL8:
            return DXGI_FORMAT_D24_UNORM_S8_UINT;
        case GL_DEPTH_COMPONENT32F:
            return DXGI_FORMAT_D32_FLOAT;
        case GL_DEPTH32F_STENCIL8:
            return DXGI_FORMAT_D32_FLOAT_S8X24_UINT;
        default:
            return DXGI_FORMAT_UNKNOWN;
        }
    }

    static size_t glGetBytePerPixels(GLenum format) {
        switch (format) {
        case GL_DEPTH_COMPONENT16:
            // VDXR: should be 2, but fails with "GL_INVALID_VALUE error generated. Memory object too small".
            return 4;
        case GL_RGBA8:
        case GL_SRGB8_ALPHA8:
        case GL_RGB10_A2:
        case GL_DEPTH24_STENCIL8:
        case GL_DEPTH_COMPONENT32F:
            return 4;
        case GL_RGBA16F:
        case GL_DEPTH32F_STENCIL8:
            return 8;
        default:
            return 0;
        }
    }

    // Splits a space-separated list in place (Vulkan extension names).
    static std::vector<const char*> ParseExtensionString(char* names) {
        std::vector<const char*> list;
        while (*names != 0) {
            list.push_back(names);
            while (*(++names) != 0) {
                if (*names == ' ') {
                    *names++ = '\0';
                    break;
                }
            }
        }
        return list;
    }

    static bool isDepthFormat(DXGI_FORMAT format) {
        return format == DXGI_FORMAT_D32_FLOAT || format == DXGI_FORMAT_D32_FLOAT_S8X24_UINT ||
               format == DXGI_FORMAT_D24_UNORM_S8_UINT || format == DXGI_FORMAT_D16_UNORM;
    }

    static inline bool isValidSwapchainRect(const XrSwapchainCreateInfo& desc, const XrRect2Di& rect) {
        if (rect.offset.x < 0 || rect.offset.y < 0 || rect.extent.width <= 0 || rect.extent.height <= 0) {
            return false;
        }

        if (rect.offset.x + rect.extent.width > (int32_t)desc.width ||
            rect.offset.y + rect.extent.height > (int32_t)desc.height) {
            return false;
        }

        return true;
    }

    static inline void setDebugName(ID3D11DeviceChild* resource, std::string_view name) {
        if (resource && !name.empty()) {
            resource->SetPrivateData(WKPDID_D3DDebugObjectName, static_cast<UINT>(name.size()), name.data());
        }
    }

    static inline void setDebugName(ID3D12Object* resource, std::string_view name) {
        if (resource && !name.empty()) {
            resource->SetPrivateData(WKPDID_D3DDebugObjectName, static_cast<UINT>(name.size()), name.data());
        }
    }

    // Vulkan entry points the runtime uses, loaded from the application's instance.
    struct VulkanDispatch {
        PFN_vkGetInstanceProcAddr vkGetInstanceProcAddr{nullptr};
        PFN_vkGetPhysicalDeviceProperties2 vkGetPhysicalDeviceProperties2{nullptr};
        PFN_vkGetPhysicalDeviceMemoryProperties vkGetPhysicalDeviceMemoryProperties{nullptr};
        PFN_vkGetImageMemoryRequirements2KHR vkGetImageMemoryRequirements2KHR{nullptr};
        PFN_vkGetDeviceQueue vkGetDeviceQueue{nullptr};
        PFN_vkQueueSubmit vkQueueSubmit{nullptr};
        PFN_vkCreateImage vkCreateImage{nullptr};
        PFN_vkDestroyImage vkDestroyImage{nullptr};
        PFN_vkAllocateMemory vkAllocateMemory{nullptr};
        PFN_vkFreeMemory vkFreeMemory{nullptr};
        PFN_vkCreateCommandPool vkCreateCommandPool{nullptr};
        PFN_vkDestroyCommandPool vkDestroyCommandPool{nullptr};
        PFN_vkAllocateCommandBuffers vkAllocateCommandBuffers{nullptr};
        PFN_vkFreeCommandBuffers vkFreeCommandBuffers{nullptr};
        PFN_vkResetCommandBuffer vkResetCommandBuffer{nullptr};
        PFN_vkBeginCommandBuffer vkBeginCommandBuffer{nullptr};
        PFN_vkCmdPipelineBarrier vkCmdPipelineBarrier{nullptr};
        PFN_vkEndCommandBuffer vkEndCommandBuffer{nullptr};
        PFN_vkGetMemoryWin32HandlePropertiesKHR vkGetMemoryWin32HandlePropertiesKHR{nullptr};
        PFN_vkBindImageMemory vkBindImageMemory{nullptr};
        PFN_vkCreateSemaphore vkCreateSemaphore{nullptr};
        PFN_vkDestroySemaphore vkDestroySemaphore{nullptr};
        PFN_vkImportSemaphoreWin32HandleKHR vkImportSemaphoreWin32HandleKHR{nullptr};
        PFN_vkCreateFence vkCreateFence{nullptr};
        PFN_vkDestroyFence vkDestroyFence{nullptr};
        PFN_vkResetFences vkResetFences{nullptr};
        PFN_vkWaitForFences vkWaitForFences{nullptr};
        PFN_vkDeviceWaitIdle vkDeviceWaitIdle{nullptr};
    };

    // OpenGL extension entry points the runtime uses.
    struct GlDispatch {
        PFNGLGETUNSIGNEDBYTEVEXTPROC glGetUnsignedBytevEXT{nullptr};
        PFNGLCREATETEXTURESPROC glCreateTextures{nullptr};
        PFNGLCREATEMEMORYOBJECTSEXTPROC glCreateMemoryObjectsEXT{nullptr};
        PFNGLDELETEMEMORYOBJECTSEXTPROC glDeleteMemoryObjectsEXT{nullptr};
        PFNGLTEXTURESTORAGEMEM2DEXTPROC glTextureStorageMem2DEXT{nullptr};
        PFNGLTEXTURESTORAGEMEM2DMULTISAMPLEEXTPROC glTextureStorageMem2DMultisampleEXT{nullptr};
        PFNGLTEXTURESTORAGEMEM3DEXTPROC glTextureStorageMem3DEXT{nullptr};
        PFNGLTEXTURESTORAGEMEM3DMULTISAMPLEEXTPROC glTextureStorageMem3DMultisampleEXT{nullptr};
        PFNGLGENSEMAPHORESEXTPROC glGenSemaphoresEXT{nullptr};
        PFNGLDELETESEMAPHORESEXTPROC glDeleteSemaphoresEXT{nullptr};
        PFNGLSEMAPHOREPARAMETERUI64VEXTPROC glSemaphoreParameterui64vEXT{nullptr};
        PFNGLSIGNALSEMAPHOREEXTPROC glSignalSemaphoreEXT{nullptr};
        PFNGLIMPORTMEMORYWIN32HANDLEEXTPROC glImportMemoryWin32HandleEXT{nullptr};
        PFNGLIMPORTSEMAPHOREWIN32HANDLEEXTPROC glImportSemaphoreWin32HandleEXT{nullptr};
    };

    // OpenGL calls need the application's context current; this makes it current for a scope.
    struct GlContext {
        HDC glDC{nullptr};
        HGLRC glRC{nullptr};
        bool valid{false};
    };

    class GlContextSwitch {
      public:
        GlContextSwitch(const GlContext& context) : m_valid(context.valid) {
            if (m_valid) {
                m_glDC = wglGetCurrentDC();
                m_glRC = wglGetCurrentContext();
                wglMakeCurrent(context.glDC, context.glRC);
            }
        }
        ~GlContextSwitch() {
            if (m_valid) {
                wglMakeCurrent(m_glDC, m_glRC);
            }
        }

      private:
        const bool m_valid;
        HDC m_glDC{nullptr};
        HGLRC m_glRC{nullptr};
    };

    static inline bool startsWith(const std::string& str, const std::string& substr) {
        return str.find(substr) == 0;
    }

    static inline bool endsWith(const std::string& str, const std::string& substr) {
        const auto pos = str.rfind(substr);
        return pos != std::string::npos && pos == str.size() - substr.size();
    }

    // NewLink: nl_protocol.h poses (quaternion x y z w, then position) to and from OpenXR.
    static inline XrPosef nlPoseToXrPose(const float* p) {
        XrPosef pose{{p[0], p[1], p[2], p[3]}, {p[4], p[5], p[6]}};
        if (pose.orientation.x == 0 && pose.orientation.y == 0 && pose.orientation.z == 0 && pose.orientation.w == 0) {
            pose.orientation.w = 1;
        }
        return pose;
    }

    static inline void xrPoseToNlPose(const XrPosef& pose, float* p) {
        p[0] = pose.orientation.x;
        p[1] = pose.orientation.y;
        p[2] = pose.orientation.z;
        p[3] = pose.orientation.w;
        p[4] = pose.position.x;
        p[5] = pose.position.y;
        p[6] = pose.position.z;
    }

} // namespace newlink_openxr::utils
