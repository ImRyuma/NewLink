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

    // https://www.khronos.org/registry/OpenXR/specs/1.0/html/xrspec.html#xrEnumerateViewConfigurations
    XrResult OpenXrRuntime::xrEnumerateViewConfigurations(XrInstance instance,
                                                          XrSystemId systemId,
                                                          uint32_t viewConfigurationTypeCapacityInput,
                                                          uint32_t* viewConfigurationTypeCountOutput,
                                                          XrViewConfigurationType* viewConfigurationTypes) {
        std::vector<XrViewConfigurationType> types;
        types.push_back(XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO);

        if (!m_instanceCreated || instance != (XrInstance)1) {
            return XR_ERROR_HANDLE_INVALID;
        }

        if (!m_systemCreated || systemId != (XrSystemId)1) {
            return XR_ERROR_SYSTEM_INVALID;
        }

        if (viewConfigurationTypeCapacityInput && viewConfigurationTypeCapacityInput < types.size()) {
            return XR_ERROR_SIZE_INSUFFICIENT;
        }

        *viewConfigurationTypeCountOutput = (uint32_t)types.size();
        if (viewConfigurationTypeCapacityInput && viewConfigurationTypes) {
            for (uint32_t i = 0; i < *viewConfigurationTypeCountOutput; i++) {
                viewConfigurationTypes[i] = types[i];
            }
        }

        return XR_SUCCESS;
    }

    // https://www.khronos.org/registry/OpenXR/specs/1.0/html/xrspec.html#xrGetViewConfigurationProperties
    XrResult OpenXrRuntime::xrGetViewConfigurationProperties(XrInstance instance,
                                                             XrSystemId systemId,
                                                             XrViewConfigurationType viewConfigurationType,
                                                             XrViewConfigurationProperties* configurationProperties) {
        if (configurationProperties->type != XR_TYPE_VIEW_CONFIGURATION_PROPERTIES) {
            return XR_ERROR_VALIDATION_FAILURE;
        }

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

        configurationProperties->viewConfigurationType = viewConfigurationType;
        // NewLink: the headset reprojects with the FOV it announced, so the views keep it.
        configurationProperties->fovMutable = XR_FALSE;

        return XR_SUCCESS;
    }

    // https://www.khronos.org/registry/OpenXR/specs/1.0/html/xrspec.html#xrEnumerateViewConfigurationViews
    XrResult OpenXrRuntime::xrEnumerateViewConfigurationViews(XrInstance instance,
                                                              XrSystemId systemId,
                                                              XrViewConfigurationType viewConfigurationType,
                                                              uint32_t viewCapacityInput,
                                                              uint32_t* viewCountOutput,
                                                              XrViewConfigurationView* views) {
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

        if (viewCapacityInput && viewCapacityInput < xr::StereoView::Count) {
            return XR_ERROR_SIZE_INSUFFICIENT;
        }

        *viewCountOutput = xr::StereoView::Count;
        if (viewCapacityInput && views) {
            for (uint32_t i = 0; i < *viewCountOutput; i++) {
                if (views[i].type != XR_TYPE_VIEW_CONFIGURATION_VIEW) {
                    return XR_ERROR_VALIDATION_FAILURE;
                }

                views[i].maxImageRectWidth = views[i].maxImageRectHeight = 16384;
                // NewLink: MSAA swapchains are resolved before composition.
                views[i].maxSwapchainSampleCount = 4;
                views[i].recommendedSwapchainSampleCount = 1;

                // NewLink: the render size the server asks for (the size it encodes).
                views[i].recommendedImageRectWidth = std::min(m_headset.width, views[i].maxImageRectWidth);
                views[i].recommendedImageRectHeight = std::min(m_headset.height, views[i].maxImageRectHeight);
            }

            if (!m_loggedResolution) {
                Log("Recommended resolution: %ux%u\n",
                    views[xr::StereoView::Left].recommendedImageRectWidth,
                    views[xr::StereoView::Left].recommendedImageRectHeight);
                m_loggedResolution = true;
            }
        }

        return XR_SUCCESS;
    }

    // https://www.khronos.org/registry/OpenXR/specs/1.0/html/xrspec.html#xrEnumerateSwapchainFormats
    XrResult OpenXrRuntime::xrEnumerateSwapchainFormats(XrSession session,
                                                        uint32_t formatCapacityInput,
                                                        uint32_t* formatCountOutput,
                                                        int64_t* formats) {
        // NewLink: the colour formats the compositor reads (preferred first) and depth formats (accepted, not used).
        static const int64_t d3dFormats[] = {
            DXGI_FORMAT_R8G8B8A8_UNORM_SRGB,
            DXGI_FORMAT_B8G8R8A8_UNORM_SRGB,
            DXGI_FORMAT_R8G8B8A8_UNORM,
            DXGI_FORMAT_B8G8R8A8_UNORM,
            DXGI_FORMAT_R16G16B16A16_FLOAT,
            DXGI_FORMAT_R10G10B10A2_UNORM,
            DXGI_FORMAT_R11G11B10_FLOAT,
            DXGI_FORMAT_B8G8R8X8_UNORM_SRGB,
            DXGI_FORMAT_B8G8R8X8_UNORM,
            DXGI_FORMAT_D32_FLOAT,
            DXGI_FORMAT_D32_FLOAT_S8X24_UINT,
            DXGI_FORMAT_D24_UNORM_S8_UINT,
            DXGI_FORMAT_D16_UNORM,
        };
        static const int64_t vkFormats[] = {
            VK_FORMAT_R8G8B8A8_SRGB,
            VK_FORMAT_B8G8R8A8_SRGB,
            VK_FORMAT_R8G8B8A8_UNORM,
            VK_FORMAT_B8G8R8A8_UNORM,
            VK_FORMAT_R16G16B16A16_SFLOAT,
            VK_FORMAT_A2B10G10R10_UNORM_PACK32,
            VK_FORMAT_D32_SFLOAT,
            VK_FORMAT_D32_SFLOAT_S8_UINT,
            VK_FORMAT_D24_UNORM_S8_UINT,
            VK_FORMAT_D16_UNORM,
        };
        static const int64_t glFormats[] = {
            GL_SRGB8_ALPHA8,
            GL_RGBA8,
            GL_RGBA16F,
            GL_RGB10_A2,
            GL_DEPTH_COMPONENT32F,
            GL_DEPTH32F_STENCIL8,
            GL_DEPTH24_STENCIL8,
            GL_DEPTH_COMPONENT16,
        };

        if (!m_sessionCreated || session != (XrSession)1) {
            return XR_ERROR_HANDLE_INVALID;
        }

        const int64_t* list = d3dFormats;
        uint32_t count = (uint32_t)std::size(d3dFormats);
        if (isVulkanSession()) {
            list = vkFormats;
            count = (uint32_t)std::size(vkFormats);
        } else if (isOpenGLSession()) {
            list = glFormats;
            count = (uint32_t)std::size(glFormats);
        }

        if (formatCapacityInput && formatCapacityInput < count) {
            return XR_ERROR_SIZE_INSUFFICIENT;
        }

        *formatCountOutput = count;
        if (formatCapacityInput && formats) {
            for (uint32_t i = 0; i < *formatCountOutput; i++) {
                formats[i] = list[i];
            }
        }

        return XR_SUCCESS;
    }

    // https://www.khronos.org/registry/OpenXR/specs/1.0/html/xrspec.html#xrCreateSwapchain
    XrResult OpenXrRuntime::xrCreateSwapchain(XrSession session,
                                              const XrSwapchainCreateInfo* createInfo,
                                              XrSwapchain* swapchain) {
        if (createInfo->type != XR_TYPE_SWAPCHAIN_CREATE_INFO) {
            return XR_ERROR_VALIDATION_FAILURE;
        }

        if (!m_sessionCreated || session != (XrSession)1) {
            return XR_ERROR_HANDLE_INVALID;
        }

        // The format of the shared texture.
        DXGI_FORMAT format = (DXGI_FORMAT)createInfo->format;
        if (isVulkanSession()) {
            format = vkToDxgiFormat((VkFormat)createInfo->format);
        } else if (isOpenGLSession()) {
            format = glToDxgiFormat((GLenum)createInfo->format);
        }
        const bool isDepth = isDepthFormat(format);
        if (!isDepth && !isColorFormat(format)) {
            return XR_ERROR_SWAPCHAIN_FORMAT_UNSUPPORTED;
        }

        // NewLink: no cube maps (cube layers are not shown).
        if (createInfo->faceCount != 1 || createInfo->sampleCount < 1 || createInfo->sampleCount > 4) {
            return XR_ERROR_SWAPCHAIN_FORMAT_UNSUPPORTED;
        }
        if (!createInfo->width || !createInfo->height || !createInfo->arraySize || !createInfo->mipCount ||
            (createInfo->sampleCount > 1 && createInfo->mipCount > 1)) {
            return XR_ERROR_VALIDATION_FAILURE;
        }

        auto xrSwapchain = std::make_unique<Swapchain>();
        xrSwapchain->xrDesc = *createInfo;
        xrSwapchain->dxgiFormat = format;
        xrSwapchain->imageCount = (createInfo->createFlags & XR_SWAPCHAIN_CREATE_STATIC_IMAGE_BIT) ? 1 : 3;

        // OpenXR requires typeless textures; shared with the application's device.
        D3D11_TEXTURE2D_DESC desc{};
        desc.Width = createInfo->width;
        desc.Height = createInfo->height;
        desc.MipLevels = createInfo->mipCount;
        desc.ArraySize = createInfo->arraySize;
        desc.Format = getTypelessFormat(format);
        desc.SampleDesc.Count = createInfo->sampleCount;
        desc.Usage = D3D11_USAGE_DEFAULT;
        desc.MiscFlags = D3D11_RESOURCE_MISC_SHARED;
        if (requireNTHandleSharing()) {
            desc.MiscFlags |= D3D11_RESOURCE_MISC_SHARED_NTHANDLE;
        }
        if (isDepth) {
            desc.BindFlags = D3D11_BIND_DEPTH_STENCIL | D3D11_BIND_SHADER_RESOURCE;
        } else {
            desc.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
            if (createInfo->usageFlags & XR_SWAPCHAIN_USAGE_UNORDERED_ACCESS_BIT) {
                desc.BindFlags |= D3D11_BIND_UNORDERED_ACCESS;
            }
            if (createInfo->mipCount > 1) {
                desc.MiscFlags |= D3D11_RESOURCE_MISC_GENERATE_MIPS;
            }
        }

        // What the compositor reads: a Texture2DArray view of the colour format (of the resolved copy for MSAA).
        D3D11_SHADER_RESOURCE_VIEW_DESC srvDesc{};
        srvDesc.Format = format;
        srvDesc.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2DARRAY;
        srvDesc.Texture2DArray.MipLevels = 1;
        srvDesc.Texture2DArray.ArraySize = createInfo->arraySize;

        for (uint32_t i = 0; i < xrSwapchain->imageCount; i++) {
            ComPtr<ID3D11Texture2D> image;
            if (FAILED(m_submissionDevice->CreateTexture2D(&desc, nullptr, image.ReleaseAndGetAddressOf()))) {
                ErrorLog("Failed to create a swapchain image (%ux%u, format %d, %u samples)\n",
                         desc.Width, desc.Height, format, desc.SampleDesc.Count);
                return XR_ERROR_RUNTIME_FAILURE;
            }
            setDebugName(image.Get(), "NewLink swapchain image");
            xrSwapchain->images.push_back(image);

            if (!isDepth && desc.SampleDesc.Count == 1) {
                ComPtr<ID3D11ShaderResourceView> srv;
                CHECK_HRCMD(m_submissionDevice->CreateShaderResourceView(image.Get(), &srvDesc, srv.ReleaseAndGetAddressOf()));
                xrSwapchain->srvs.push_back(srv);
            }
        }

        if (!isDepth && desc.SampleDesc.Count > 1) {
            D3D11_TEXTURE2D_DESC resolvedDesc = desc;
            resolvedDesc.SampleDesc.Count = 1;
            resolvedDesc.MiscFlags = 0;
            resolvedDesc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
            CHECK_HRCMD(m_submissionDevice->CreateTexture2D(
                &resolvedDesc, nullptr, xrSwapchain->resolved.ReleaseAndGetAddressOf()));
            CHECK_HRCMD(m_submissionDevice->CreateShaderResourceView(
                xrSwapchain->resolved.Get(), &srvDesc, xrSwapchain->resolvedSrv.ReleaseAndGetAddressOf()));
        }

        *swapchain = (XrSwapchain)xrSwapchain.release();

        // Maintain a list of known swapchains for validation and cleanup.
        {
            std::unique_lock lock(m_swapchainsMutex);
            m_swapchains.insert(*swapchain);
        }

        return XR_SUCCESS;
    }

    // https://www.khronos.org/registry/OpenXR/specs/1.0/html/xrspec.html#xrDestroySwapchain
    XrResult OpenXrRuntime::xrDestroySwapchain(XrSwapchain swapchain) {
        std::unique_lock lock(m_swapchainsMutex);

        if (!m_swapchains.count(swapchain)) {
            return XR_ERROR_HANDLE_INVALID;
        }

        Swapchain* xrSwapchain = (Swapchain*)swapchain;
        // The application's views of the images go first (it may still be using them: flush its queue).
        if (!xrSwapchain->vkImages.empty() || !xrSwapchain->glImages.empty() || !xrSwapchain->d3d12Images.empty()) {
            flushAppQueue();
        }
        cleanupSwapchainImagesVulkan(*xrSwapchain);
        cleanupSwapchainImagesOpenGL(*xrSwapchain);
        delete xrSwapchain;
        m_swapchains.erase(swapchain);

        return XR_SUCCESS;
    }

    // https://www.khronos.org/registry/OpenXR/specs/1.0/html/xrspec.html#xrEnumerateSwapchainImages
    XrResult OpenXrRuntime::xrEnumerateSwapchainImages(XrSwapchain swapchain,
                                                       uint32_t imageCapacityInput,
                                                       uint32_t* imageCountOutput,
                                                       XrSwapchainImageBaseHeader* images) {
        std::unique_lock lock(m_swapchainsMutex);

        if (!m_swapchains.count(swapchain)) {
            return XR_ERROR_HANDLE_INVALID;
        }

        Swapchain& xrSwapchain = *(Swapchain*)swapchain;

        if (imageCapacityInput && imageCapacityInput < xrSwapchain.imageCount) {
            return XR_ERROR_SIZE_INSUFFICIENT;
        }

        *imageCountOutput = xrSwapchain.imageCount;
        if (imageCapacityInput && images) {
            if (isD3D12Session()) {
                return getSwapchainImagesD3D12(
                    xrSwapchain, reinterpret_cast<XrSwapchainImageD3D12KHR*>(images), *imageCountOutput);
            } else if (isVulkanSession()) {
                return getSwapchainImagesVulkan(
                    xrSwapchain, reinterpret_cast<XrSwapchainImageVulkanKHR*>(images), *imageCountOutput);
            } else if (isOpenGLSession()) {
                return getSwapchainImagesOpenGL(
                    xrSwapchain, reinterpret_cast<XrSwapchainImageOpenGLKHR*>(images), *imageCountOutput);
            }
            return getSwapchainImagesD3D11(
                xrSwapchain, reinterpret_cast<XrSwapchainImageD3D11KHR*>(images), *imageCountOutput);
        }

        return XR_SUCCESS;
    }

    // https://www.khronos.org/registry/OpenXR/specs/1.0/html/xrspec.html#xrAcquireSwapchainImage
    XrResult OpenXrRuntime::xrAcquireSwapchainImage(XrSwapchain swapchain,
                                                    const XrSwapchainImageAcquireInfo* acquireInfo,
                                                    uint32_t* index) {
        if (acquireInfo && acquireInfo->type != XR_TYPE_SWAPCHAIN_IMAGE_ACQUIRE_INFO) {
            return XR_ERROR_VALIDATION_FAILURE;
        }

        std::unique_lock lock(m_swapchainsMutex);

        if (!m_swapchains.count(swapchain)) {
            return XR_ERROR_HANDLE_INVALID;
        }

        Swapchain& xrSwapchain = *(Swapchain*)swapchain;

        // Check that we can acquire an image.
        if (xrSwapchain.frozen || xrSwapchain.acquiredIndices.size() == xrSwapchain.imageCount) {
            return XR_ERROR_CALL_ORDER_INVALID;
        }

        const int imageIndex = xrSwapchain.nextIndex;
        xrSwapchain.acquiredIndices.push_back(imageIndex);
        xrSwapchain.frozen = !!(xrSwapchain.xrDesc.createFlags & XR_SWAPCHAIN_CREATE_STATIC_IMAGE_BIT);
        xrSwapchain.nextIndex = (imageIndex + 1) % xrSwapchain.imageCount;

        *index = imageIndex;

        return XR_SUCCESS;
    }

    // https://www.khronos.org/registry/OpenXR/specs/1.0/html/xrspec.html#xrWaitSwapchainImage
    XrResult OpenXrRuntime::xrWaitSwapchainImage(XrSwapchain swapchain, const XrSwapchainImageWaitInfo* waitInfo) {
        if (waitInfo->type != XR_TYPE_SWAPCHAIN_IMAGE_WAIT_INFO) {
            return XR_ERROR_VALIDATION_FAILURE;
        }

        std::unique_lock lock(m_swapchainsMutex);

        if (!m_swapchains.count(swapchain)) {
            return XR_ERROR_HANDLE_INVALID;
        }

        Swapchain& xrSwapchain = *(Swapchain*)swapchain;

        // Check an image is acquired but not waited.
        if (xrSwapchain.acquiredIndices.empty() || xrSwapchain.acquiredIndices.front() == xrSwapchain.lastWaitedIndex) {
            return XR_ERROR_CALL_ORDER_INVALID;
        }

        // NewLink: no wait (see serializeAppFrame()).
        xrSwapchain.lastWaitedIndex = xrSwapchain.acquiredIndices.front();

        return XR_SUCCESS;
    }

    // https://www.khronos.org/registry/OpenXR/specs/1.0/html/xrspec.html#xrReleaseSwapchainImage
    XrResult OpenXrRuntime::xrReleaseSwapchainImage(XrSwapchain swapchain,
                                                    const XrSwapchainImageReleaseInfo* releaseInfo) {
        if (releaseInfo && releaseInfo->type != XR_TYPE_SWAPCHAIN_IMAGE_RELEASE_INFO) {
            return XR_ERROR_VALIDATION_FAILURE;
        }

        std::unique_lock lock(m_swapchainsMutex);

        if (!m_swapchains.count(swapchain)) {
            return XR_ERROR_HANDLE_INVALID;
        }

        Swapchain& xrSwapchain = *(Swapchain*)swapchain;

        // Check an image is acquired and waited.
        if (xrSwapchain.acquiredIndices.empty() || xrSwapchain.acquiredIndices.front() != xrSwapchain.lastWaitedIndex) {
            return XR_ERROR_CALL_ORDER_INVALID;
        }

        // Update the state of the swapchain.
        xrSwapchain.lastReleasedIndex = xrSwapchain.lastWaitedIndex;
        xrSwapchain.lastWaitedIndex = -1;
        xrSwapchain.acquiredIndices.pop_front();

        return XR_SUCCESS;
    }

} // namespace newlink_openxr
