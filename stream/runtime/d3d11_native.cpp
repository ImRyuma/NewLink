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

    // https://www.khronos.org/registry/OpenXR/specs/1.0/html/xrspec.html#xrGetD3D11GraphicsRequirementsKHR
    XrResult OpenXrRuntime::xrGetD3D11GraphicsRequirementsKHR(XrInstance instance,
                                                              XrSystemId systemId,
                                                              XrGraphicsRequirementsD3D11KHR* graphicsRequirements) {
        if (graphicsRequirements->type != XR_TYPE_GRAPHICS_REQUIREMENTS_D3D11_KHR) {
            return XR_ERROR_VALIDATION_FAILURE;
        }

        if (!has_XR_KHR_D3D11_enable) {
            return XR_ERROR_FUNCTION_UNSUPPORTED;
        }

        if (!m_instanceCreated || instance != (XrInstance)1) {
            return XR_ERROR_HANDLE_INVALID;
        }

        if (!m_systemCreated || systemId != (XrSystemId)1) {
            return XR_ERROR_SYSTEM_INVALID;
        }

        // NewLink: the server's GPU (the shared textures must live on the adapter it encodes on).
        memcpy(&graphicsRequirements->adapterLuid, &m_adapterLuid, sizeof(LUID));
        graphicsRequirements->minFeatureLevel = D3D_FEATURE_LEVEL_11_0;

        m_graphicsRequirementQueried = true;

        return XR_SUCCESS;
    }

    // NewLink: as in VDXR, the runtime composes on a D3D11 device of its own, on the server's adapter. Every graphics
    // API (Direct3D 11 included) renders into shared textures made on it, and signals a shared fence at xrEndFrame().
    void OpenXrRuntime::initializeSubmissionDevice(const char* appGraphicsApi) {
        ComPtr<IDXGIFactory1> dxgiFactory;
        CHECK_HRCMD(CreateDXGIFactory1(IID_PPV_ARGS(dxgiFactory.ReleaseAndGetAddressOf())));

        ComPtr<IDXGIAdapter1> dxgiAdapter;
        for (UINT adapterIndex = 0;; adapterIndex++) {
            // EnumAdapters1 fails with DXGI_ERROR_NOT_FOUND past the last adapter.
            CHECK_HRCMD(dxgiFactory->EnumAdapters1(adapterIndex, dxgiAdapter.ReleaseAndGetAddressOf()));

            DXGI_ADAPTER_DESC1 desc;
            CHECK_HRCMD(dxgiAdapter->GetDesc1(&desc));
            if (!memcmp(&desc.AdapterLuid, &m_adapterLuid, sizeof(LUID))) {
                Log("Using %s on adapter: %ls\n", appGraphicsApi, desc.Description);
                m_gpuVendor = desc.VendorId;
                break;
            }
        }

        ComPtr<ID3D11Device> device;
        ComPtr<ID3D11DeviceContext> context;
        D3D_FEATURE_LEVEL featureLevel = D3D_FEATURE_LEVEL_11_1;
        CHECK_HRCMD(D3D11CreateDevice(dxgiAdapter.Get(),
                                      D3D_DRIVER_TYPE_UNKNOWN,
                                      nullptr,
                                      D3D11_CREATE_DEVICE_BGRA_SUPPORT,
                                      &featureLevel,
                                      1,
                                      D3D11_SDK_VERSION,
                                      device.ReleaseAndGetAddressOf(),
                                      nullptr,
                                      context.ReleaseAndGetAddressOf()));
        CHECK_HRCMD(device.As(&m_submissionDevice));
        CHECK_HRCMD(context.As(&m_submissionContext));
        CHECK_HRCMD(m_submissionDevice->CreateFence(
            0, D3D11_FENCE_FLAG_SHARED, IID_PPV_ARGS(m_submissionFence.ReleaseAndGetAddressOf())));
        m_fenceValue = 0;
        CHECK_MSG(m_compositor.Init(m_submissionDevice.Get(), m_submissionContext.Get()), "Compositor initialization");
    }

    void OpenXrRuntime::cleanupSubmissionDevice() {
        m_compositor.Reset();
        if (m_submissionContext) {
            m_submissionContext->ClearState();
            m_submissionContext->Flush();
        }
        m_submissionFence.Reset();
        m_submissionContext.Reset();
        m_submissionDevice.Reset();
    }

    bool OpenXrRuntime::requireNTHandleSharing() const {
        // VDXR: the Intel ARC driver does not share KMT handles with Vulkan or OpenGL.
        return m_gpuVendor == 0x8086 && (m_vkDevice || m_glContext.valid);
    }

    // Handles of the swapchain images, to import them into the application's device. NT handles (see
    // requireNTHandleSharing()) belong to the caller, which closes them.
    std::vector<HANDLE> OpenXrRuntime::getSwapchainImages(Swapchain& xrSwapchain) {
        std::vector<HANDLE> handles;
        for (const auto& image : xrSwapchain.images) {
            ComPtr<IDXGIResource1> dxgiResource;
            CHECK_HRCMD(image.As(&dxgiResource));
            HANDLE handle;
            if (!requireNTHandleSharing()) {
                CHECK_HRCMD(dxgiResource->GetSharedHandle(&handle));
            } else {
                CHECK_HRCMD(dxgiResource->CreateSharedHandle(nullptr, GENERIC_ALL, nullptr, &handle));
            }
            handles.push_back(handle);
        }
        return handles;
    }

    // The submission context waits (on the GPU) for the fence value the application's queue signals.
    void OpenXrRuntime::waitOnSubmissionDevice() {
        CHECK_HRCMD(m_submissionContext->Wait(m_submissionFence.Get(), m_fenceValue));
    }

    // Orders the application's rendering of this frame before the composition.
    // shortcut: no fence the other way; the application only writes an image again imageCount (3) frames later, so the
    // composition would have to be 3 frames late to read it while it changes. Add a wait in xrWaitSwapchainImage() if
    // that ever shows.
    void OpenXrRuntime::serializeAppFrame() {
        if (isD3D12Session()) {
            serializeD3D12Frame();
        } else if (isVulkanSession()) {
            serializeVulkanFrame();
        } else if (isOpenGLSession()) {
            serializeOpenGLFrame();
        } else if (isD3D11Session()) {
            serializeD3D11Frame();
        }
    }

    void OpenXrRuntime::flushAppQueue() {
        if (isD3D12Session()) {
            flushD3D12CommandQueue();
        } else if (isVulkanSession()) {
            flushVulkanCommandQueue();
        } else if (isOpenGLSession()) {
            flushOpenGLContext();
        } else if (isD3D11Session()) {
            m_d3d11Context->Flush();
        }
    }

    XrResult OpenXrRuntime::initializeD3D11(const XrGraphicsBindingD3D11KHR& d3dBindings) {
        if (!d3dBindings.device) {
            return XR_ERROR_GRAPHICS_DEVICE_INVALID;
        }

        // Check that this is the correct adapter for the HMD.
        ComPtr<IDXGIDevice> dxgiDevice;
        CHECK_HRCMD(d3dBindings.device->QueryInterface(IID_PPV_ARGS(dxgiDevice.ReleaseAndGetAddressOf())));

        ComPtr<IDXGIAdapter> dxgiAdapter;
        CHECK_HRCMD(dxgiDevice->GetAdapter(dxgiAdapter.ReleaseAndGetAddressOf()));

        DXGI_ADAPTER_DESC desc;
        CHECK_HRCMD(dxgiAdapter->GetDesc(&desc));

        if (memcmp(&desc.AdapterLuid, &m_adapterLuid, sizeof(LUID))) {
            Log("The application renders on another GPU than the NewLink server\n");
            return XR_ERROR_GRAPHICS_DEVICE_INVALID;
        }

        // Fences need Windows 10 1703 (ID3D11Device5).
        ComPtr<ID3D11DeviceContext> context;
        d3dBindings.device->GetImmediateContext(context.ReleaseAndGetAddressOf());
        if (FAILED(d3dBindings.device->QueryInterface(IID_PPV_ARGS(m_d3d11Device.ReleaseAndGetAddressOf()))) ||
            FAILED(context.As(&m_d3d11Context))) {
            Log("The application's D3D11 device does not support fences\n");
            m_d3d11Device.Reset();
            return XR_ERROR_GRAPHICS_DEVICE_INVALID;
        }

        initializeSubmissionDevice("D3D11");

        HANDLE fenceHandle = nullptr;
        CHECK_HRCMD(m_submissionFence->CreateSharedHandle(nullptr, GENERIC_ALL, nullptr, &fenceHandle));
        const HRESULT hr = m_d3d11Device->OpenSharedFence(fenceHandle, IID_PPV_ARGS(m_d3d11Fence.ReleaseAndGetAddressOf()));
        CloseHandle(fenceHandle);
        CHECK_HRCMD(hr);

        return XR_SUCCESS;
    }

    void OpenXrRuntime::cleanupD3D11() {
        m_d3d11Fence.Reset();
        m_d3d11Context.Reset();
        m_d3d11Device.Reset();
    }

    bool OpenXrRuntime::isD3D11Session() const {
        return !!m_d3d11Device;
    }

    XrResult OpenXrRuntime::getSwapchainImagesD3D11(Swapchain& xrSwapchain,
                                                    XrSwapchainImageD3D11KHR* d3d11Images,
                                                    uint32_t count) {
        if (xrSwapchain.d3d11Images.empty()) {
            for (HANDLE handle : getSwapchainImages(xrSwapchain)) {
                ComPtr<ID3D11Texture2D> texture;
                CHECK_HRCMD(m_d3d11Device->OpenSharedResource(handle, IID_PPV_ARGS(texture.ReleaseAndGetAddressOf())));
                xrSwapchain.d3d11Images.push_back(texture);
            }
        }

        for (uint32_t i = 0; i < count; i++) {
            if (d3d11Images[i].type != XR_TYPE_SWAPCHAIN_IMAGE_D3D11_KHR) {
                return XR_ERROR_VALIDATION_FAILURE;
            }
            d3d11Images[i].texture = xrSwapchain.d3d11Images[i].Get();
        }

        return XR_SUCCESS;
    }

    void OpenXrRuntime::serializeD3D11Frame() {
        m_fenceValue++;
        CHECK_HRCMD(m_d3d11Context->Signal(m_d3d11Fence.Get(), m_fenceValue));
        m_d3d11Context->Flush();
        waitOnSubmissionDevice();
    }

} // namespace newlink_openxr
