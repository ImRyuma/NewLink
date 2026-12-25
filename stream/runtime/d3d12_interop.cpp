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

// Implements the necessary support for the XR_KHR_D3D12_enable extension:
// https://www.khronos.org/registry/OpenXR/specs/1.0/html/xrspec.html#XR_KHR_D3D12_enable

namespace newlink_openxr {

    using namespace newlink_openxr::log;
    using namespace newlink_openxr::utils;

    // https://www.khronos.org/registry/OpenXR/specs/1.0/html/xrspec.html#xrGetD3D12GraphicsRequirementsKHR
    XrResult OpenXrRuntime::xrGetD3D12GraphicsRequirementsKHR(XrInstance instance,
                                                              XrSystemId systemId,
                                                              XrGraphicsRequirementsD3D12KHR* graphicsRequirements) {
        if (graphicsRequirements->type != XR_TYPE_GRAPHICS_REQUIREMENTS_D3D12_KHR) {
            return XR_ERROR_VALIDATION_FAILURE;
        }

        if (!has_XR_KHR_D3D12_enable) {
            return XR_ERROR_FUNCTION_UNSUPPORTED;
        }

        if (!m_instanceCreated || instance != (XrInstance)1) {
            return XR_ERROR_HANDLE_INVALID;
        }

        if (!m_systemCreated || systemId != (XrSystemId)1) {
            return XR_ERROR_SYSTEM_INVALID;
        }

        if (!ensureServer()) {
            return XR_ERROR_SYSTEM_INVALID;
        }

        memcpy(&graphicsRequirements->adapterLuid, &m_adapterLuid, sizeof(LUID));
        graphicsRequirements->minFeatureLevel = D3D_FEATURE_LEVEL_12_0;

        m_graphicsRequirementQueried = true;

        return XR_SUCCESS;
    }

    // Initialize all the resources needed for D3D12 interoperation with the D3D11 backend.
    XrResult OpenXrRuntime::initializeD3D12(const XrGraphicsBindingD3D12KHR& d3dBindings) {
        if (!d3dBindings.device || !d3dBindings.queue) {
            return XR_ERROR_GRAPHICS_DEVICE_INVALID;
        }

        const auto adapterLuid = d3dBindings.device->GetAdapterLuid();
        if (memcmp(&adapterLuid, &m_adapterLuid, sizeof(LUID))) {
            Log("The application renders on another GPU than the NewLink server\n");
            return XR_ERROR_GRAPHICS_DEVICE_INVALID;
        }

        m_d3d12Device = d3dBindings.device;
        m_d3d12CommandQueue = d3dBindings.queue;

        // Create the device the runtime composes on.
        initializeSubmissionDevice("D3D12");

        // We will use a shared fence to synchronize between the D3D12 queue and the D3D11
        // context.
        HANDLE fenceHandle = nullptr;
        CHECK_HRCMD(m_submissionFence->CreateSharedHandle(nullptr, GENERIC_ALL, nullptr, &fenceHandle));
        const HRESULT hr =
            m_d3d12Device->OpenSharedHandle(fenceHandle, IID_PPV_ARGS(m_d3d12Fence.ReleaseAndGetAddressOf()));
        CloseHandle(fenceHandle);
        CHECK_HRCMD(hr);

        // We will need command lists to perform layout transitions.
        CHECK_HRCMD(m_d3d12Device->CreateCommandAllocator(
            D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(m_d3d12CommandAllocator.ReleaseAndGetAddressOf())));
        CHECK_HRCMD(m_d3d12Device->CreateCommandList(0,
                                                     D3D12_COMMAND_LIST_TYPE_DIRECT,
                                                     m_d3d12CommandAllocator.Get(),
                                                     nullptr,
                                                     IID_PPV_ARGS(m_d3d12CommandList.ReleaseAndGetAddressOf())));
        CHECK_HRCMD(m_d3d12CommandList->Close());


        return XR_SUCCESS;
    }

    void OpenXrRuntime::cleanupD3D12() {
        flushD3D12CommandQueue();

        m_d3d12CommandList.Reset();
        m_d3d12CommandAllocator.Reset();
        m_d3d12Fence.Reset();
        m_d3d12CommandQueue.Reset();
        m_d3d12Device.Reset();
    }

    bool OpenXrRuntime::isD3D12Session() const {
        return !!m_d3d12Device;
    }

    // Retrieve the swapchain images (ID3D12Resource) for the application to use.
    XrResult OpenXrRuntime::getSwapchainImagesD3D12(Swapchain& xrSwapchain,
                                                    XrSwapchainImageD3D12KHR* d3d12Images,
                                                    uint32_t count) {
        // Detect whether this is the first call for this swapchain.
        const bool initialized = !xrSwapchain.d3d12Images.empty();

        const bool needTransition = xrSwapchain.xrDesc.usageFlags & (XR_SWAPCHAIN_USAGE_COLOR_ATTACHMENT_BIT |
                                                                     XR_SWAPCHAIN_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT);

        std::vector<HANDLE> textureHandles;
        if (!initialized) {
            // Query the swapchain textures.
            textureHandles = getSwapchainImages(xrSwapchain);

            if (needTransition) {
                // We keep our code simple by only using a single command list, which means we must wait before reusing
                // it.
                flushD3D12CommandQueue();

                // Prepare to execute barriers.
                CHECK_HRCMD(m_d3d12CommandList->Reset(m_d3d12CommandAllocator.Get(), nullptr));
            }
        }

        // Export each D3D11 texture to D3D12.
        for (uint32_t i = 0; i < count; i++) {
            if (d3d12Images[i].type != XR_TYPE_SWAPCHAIN_IMAGE_D3D12_KHR) {
                return XR_ERROR_VALIDATION_FAILURE;
            }

            if (!initialized) {
                // Create an imported texture on the D3D12 device.
                ComPtr<ID3D12Resource> d3d12Resource;
                CHECK_HRCMD(m_d3d12Device->OpenSharedHandle(textureHandles[i],
                                                            IID_PPV_ARGS(d3d12Resource.ReleaseAndGetAddressOf())));
                setDebugName(d3d12Resource.Get(), "NewLink swapchain image");
                if (requireNTHandleSharing()) {
                    CloseHandle(textureHandles[i]);
                }

                xrSwapchain.d3d12Images.push_back(d3d12Resource);

                if (needTransition) {
                    D3D12_RESOURCE_BARRIER barrier{};
                    barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
                    barrier.Transition.pResource = d3d12Resource.Get();
                    barrier.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
                    barrier.Transition.StateBefore = D3D12_RESOURCE_STATE_COMMON;
                    barrier.Transition.StateAfter =
                        xrSwapchain.xrDesc.usageFlags & XR_SWAPCHAIN_USAGE_COLOR_ATTACHMENT_BIT
                            ? D3D12_RESOURCE_STATE_RENDER_TARGET
                            : D3D12_RESOURCE_STATE_DEPTH_WRITE;
                    m_d3d12CommandList->ResourceBarrier(1, &barrier);
                }
            }

            d3d12Images[i].texture = xrSwapchain.d3d12Images[i].Get();

            if (i == 0) {
                const auto& desc = d3d12Images[i].texture->GetDesc();

            }

        }

        if (!initialized && needTransition) {
            // Transition all images to the desired state.
            CHECK_HRCMD(m_d3d12CommandList->Close());
            m_d3d12CommandQueue->ExecuteCommandLists(
                1, reinterpret_cast<ID3D12CommandList**>(m_d3d12CommandList.GetAddressOf()));
        }

        return XR_SUCCESS;
    }

    // Wait for all pending commands to finish.
    void OpenXrRuntime::flushD3D12CommandQueue() {
        if (m_d3d12CommandQueue && m_d3d12Fence) {
            m_fenceValue++;
            m_d3d12CommandQueue->Signal(m_d3d12Fence.Get(), m_fenceValue);
            const HANDLE eventHandle = CreateEventEx(nullptr, nullptr, 0, EVENT_ALL_ACCESS);
            CHECK_HRCMD(m_d3d12Fence->SetEventOnCompletion(m_fenceValue, eventHandle));
            WaitForSingleObject(eventHandle, INFINITE);
            CloseHandle(eventHandle);
        }
    }

    // Orders the D3D12 queue's work before the composition (submission context).
    void OpenXrRuntime::serializeD3D12Frame() {
        m_fenceValue++;
        CHECK_HRCMD(m_d3d12CommandQueue->Signal(m_d3d12Fence.Get(), m_fenceValue));

        waitOnSubmissionDevice();
    }

} // namespace newlink_openxr
