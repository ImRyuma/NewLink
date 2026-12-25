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

#include "../src/thread_qos.h"
#include "log.h"
#include "runtime.h"
#include "utils.h"

namespace newlink_openxr {

    using namespace newlink_openxr::log;
    using namespace newlink_openxr::utils;
    using namespace xr::math;

    // https://www.khronos.org/registry/OpenXR/specs/1.0/html/xrspec.html#xrWaitFrame
    XrResult OpenXrRuntime::xrWaitFrame(XrSession session,
                                        const XrFrameWaitInfo* frameWaitInfo,
                                        XrFrameState* frameState) {
        if ((frameWaitInfo && frameWaitInfo->type != XR_TYPE_FRAME_WAIT_INFO) ||
            frameState->type != XR_TYPE_FRAME_STATE) {
            return XR_ERROR_VALIDATION_FAILURE;
        }

        if (!m_sessionCreated || session != (XrSession)1) {
            return XR_ERROR_HANDLE_INVALID;
        }

        if (!m_sessionBegun || m_sessionState == XR_SESSION_STATE_IDLE || m_sessionState == XR_SESSION_STATE_EXITING) {
            return XR_ERROR_SESSION_NOT_RUNNING;
        }

        // NewLink: visible while the server streams to the headset (it may restart: map it again).
        m_server.Open();
        m_isVisible = m_server.IsConnected();
        updateSessionState();

        // NewLink: recentering, like SteamVR's "reset seated position": the headset menu's Recenter button flips
        // nlp::kHeadRecenter and LOCAL moves to where the head is now. Here and not in xrSyncActions: games without
        // controller bindings need it too.
        {
            nlp::Tracking tracking{};
            if (m_server.GetTracking(&tracking)) {
                const int bit = (tracking.head_flags & nlp::kHeadRecenter) ? 1 : 0;
                if (m_recenterBit >= 0 && bit != m_recenterBit) {
                    m_recenterRequested = m_recenterEventPending = true;
                    Log("Recentering asked from the headset\n");
                }
                m_recenterBit = bit;
            }
        }

        frameState->shouldRender =
            (!m_sessionStopping && !m_sessionExiting && !m_sessionLossPending && m_isVisible) ? XR_TRUE : XR_FALSE;

        const XrDuration period = (XrDuration)(1e9 / m_displayRefreshRate);

        // Critical section.
        {
            std::unique_lock lock(m_frameMutex);

            // Wait for a call to xrBeginFrame() to match the previous call to xrWaitFrame().
            m_frameCondVar.wait(lock, [&] { return m_frameBegun == m_frameWaited; });

            waitForGpu(lock);

            // NewLink: the headset sends one tracking sample per display frame; waiting for it paces the application
            // at the headset's refresh rate. Without a headset, frames are paced by the clock.
            lock.unlock();
            if (!m_isVisible || !m_server.WaitForTracking((DWORD)(2 * period / 1'000'000) + 1)) {
                std::this_thread::sleep_for(std::chrono::nanoseconds(m_isVisible ? 0 : period));
            }
            lock.lock();

            // shortcut: the display time is one frame from now; the headset reprojects to its own display time
            // and measures the real pipeline latency (UpdatePrediction). Upgrade with a clock sync to the headset.
            frameState->predictedDisplayTime = nowXrTime() + period;
            // OpenXR rules: display times must increase.
            if (frameState->predictedDisplayTime <= m_lastPredictedDisplayTime) {
                frameState->predictedDisplayTime = m_lastPredictedDisplayTime + 1;
            }
            m_lastPredictedDisplayTime = frameState->predictedDisplayTime;
            frameState->predictedDisplayPeriod = period;

            m_frameWaited++;
            m_gpuPacer.Started(m_frameWaited, nowXrTime());
        }

        return XR_SUCCESS;
    }

    // https://www.khronos.org/registry/OpenXR/specs/1.0/html/xrspec.html#xrBeginFrame
    XrResult OpenXrRuntime::xrBeginFrame(XrSession session, const XrFrameBeginInfo* frameBeginInfo) {
        if (frameBeginInfo && frameBeginInfo->type != XR_TYPE_FRAME_BEGIN_INFO) {
            return XR_ERROR_VALIDATION_FAILURE;
        }

        if (!m_sessionCreated || session != (XrSession)1) {
            return XR_ERROR_HANDLE_INVALID;
        }

        if (!m_sessionBegun || m_sessionState == XR_SESSION_STATE_IDLE || m_sessionState == XR_SESSION_STATE_EXITING) {
            return XR_ERROR_SESSION_NOT_RUNNING;
        }

        bool frameDiscarded = false;

        // Critical section.
        {
            std::unique_lock lock(m_frameMutex);

            if (m_frameWaited == m_frameCompleted || m_frameBegun == m_frameWaited) {
                return XR_ERROR_CALL_ORDER_INVALID;
            }

            if (m_frameBegun != m_frameWaited && m_frameWaited == m_frameCompleted + 1) {
                // Wait for a call to xrEndFrame() to match the previous call to xrBeginFrame().
                m_frameCondVar.wait(lock, [&] { return m_frameCompleted == m_frameBegun; });
            } else {
                frameDiscarded = true;
            }

            // Per spec: "A successful call to xrBeginFrame again with no intervening xrEndFrame call must result in the
            // success code XR_FRAME_DISCARDED being returned from xrBeginFrame. In this case it is assumed that the
            // xrBeginFrame refers to the next frame and the previously begun frame is forfeited by the application."
            // Therefore, we always advance m_frameBegun even upon discard.
            m_frameBegun = m_frameWaited;

            // Signal xrWaitFrame().
            m_frameCondVar.notify_all();
        }

        return !frameDiscarded ? XR_SUCCESS : XR_FRAME_DISCARDED;
    }

    // https://www.khronos.org/registry/OpenXR/specs/1.0/html/xrspec.html#xrEndFrame
    XrResult OpenXrRuntime::xrEndFrame(XrSession session, const XrFrameEndInfo* frameEndInfo) {
        if (frameEndInfo->type != XR_TYPE_FRAME_END_INFO) {
            return XR_ERROR_VALIDATION_FAILURE;
        }

        if (!m_sessionCreated || session != (XrSession)1) {
            return XR_ERROR_HANDLE_INVALID;
        }

        if (!m_sessionBegun || m_sessionState == XR_SESSION_STATE_IDLE || m_sessionState == XR_SESSION_STATE_EXITING) {
            return XR_ERROR_SESSION_NOT_RUNNING;
        }

        if (frameEndInfo->environmentBlendMode != XR_ENVIRONMENT_BLEND_MODE_OPAQUE) {
            return XR_ERROR_ENVIRONMENT_BLEND_MODE_UNSUPPORTED;
        }

        if (frameEndInfo->displayTime <= 0) {
            return XR_ERROR_TIME_INVALID;
        }

        if (frameEndInfo->layerCount > XR_MIN_COMPOSITION_LAYERS_SUPPORTED) {
            return XR_ERROR_LAYER_LIMIT_EXCEEDED;
        }

        // Critical section.
        {
            std::unique_lock lock1(m_swapchainsMutex);
            std::unique_lock lock2(m_frameMutex);

            if (m_frameBegun == m_frameCompleted) {
                return XR_ERROR_CALL_ORDER_INVALID;
            }

            for (uint32_t i = 0; i < frameEndInfo->layerCount; i++) {
                const XrResult result = validateLayer(frameEndInfo->layers[i]);
                if (XR_FAILED(result)) {
                    return result;
                }
            }

            if (m_isVisible && frameEndInfo->layerCount) {
                composeFrame(*frameEndInfo);
            }

            m_frameCompleted = m_frameBegun;
            updateSessionState();

            // Signal xrBeginFrame().
            m_frameCondVar.notify_all();
        }

        return XR_SUCCESS;
    }

    // NewLink: the checks VDXR's handleProjectionLayer() and quad layer code made.
    XrResult OpenXrRuntime::validateLayer(const XrCompositionLayerBaseHeader* layer) {
        if (!layer) {
            return XR_ERROR_LAYER_INVALID;
        }
        {
            std::shared_lock lock(m_actionsAndSpacesMutex);
            if (!m_spaces.count(layer->space)) {
                return XR_ERROR_HANDLE_INVALID;
            }
        }

        const auto checkSubImage = [&](const XrSwapchainSubImage& subImage) {
            if (!m_swapchains.count(subImage.swapchain)) {
                return XR_ERROR_HANDLE_INVALID;
            }
            const Swapchain& xrSwapchain = *(Swapchain*)subImage.swapchain;
            if (xrSwapchain.lastReleasedIndex == -1) {
                return XR_ERROR_LAYER_INVALID;
            }
            if (subImage.imageArrayIndex >= xrSwapchain.xrDesc.arraySize) {
                return XR_ERROR_VALIDATION_FAILURE;
            }
            if (!isValidSwapchainRect(xrSwapchain.xrDesc, subImage.imageRect)) {
                return XR_ERROR_SWAPCHAIN_RECT_INVALID;
            }
            return XR_SUCCESS;
        };

        if (layer->type == XR_TYPE_COMPOSITION_LAYER_PROJECTION) {
            const auto& proj = *reinterpret_cast<const XrCompositionLayerProjection*>(layer);
            if (proj.viewCount != xr::StereoView::Count) {
                return XR_ERROR_VALIDATION_FAILURE;
            }
            for (uint32_t i = 0; i < proj.viewCount; i++) {
                if (!Quaternion::IsNormalized(proj.views[i].pose.orientation)) {
                    return XR_ERROR_POSE_INVALID;
                }
                const XrResult result = checkSubImage(proj.views[i].subImage);
                if (XR_FAILED(result)) {
                    return result;
                }
            }
            return XR_SUCCESS;
        }
        if (layer->type == XR_TYPE_COMPOSITION_LAYER_QUAD) {
            const auto& quad = *reinterpret_cast<const XrCompositionLayerQuad*>(layer);
            if (!Quaternion::IsNormalized(quad.pose.orientation)) {
                return XR_ERROR_POSE_INVALID;
            }
            return checkSubImage(quad.subImage);
        }
        return XR_ERROR_LAYER_INVALID;
    }

    // The swapchain image a layer shows, as the compositor reads it.
    bool OpenXrRuntime::getLayerSource(const XrSwapchainSubImage& subImage, Compositor::Source& source) {
        Swapchain& xrSwapchain = *(Swapchain*)subImage.swapchain;
        if (isDepthFormat(xrSwapchain.dxgiFormat)) {
            return false;
        }
        const UINT slice = subImage.imageArrayIndex;
        if (xrSwapchain.resolved) {
            const UINT subresource = D3D11CalcSubresource(0, slice, 1);
            m_submissionContext->ResolveSubresource(xrSwapchain.resolved.Get(),
                                                    subresource,
                                                    xrSwapchain.images[xrSwapchain.lastReleasedIndex].Get(),
                                                    subresource,
                                                    xrSwapchain.dxgiFormat);
            source.srv = xrSwapchain.resolvedSrv.Get();
        } else {
            source.srv = xrSwapchain.srvs[xrSwapchain.lastReleasedIndex].Get();
        }
        source.arraySlice = slice;
        source.width = xrSwapchain.xrDesc.width;
        source.height = xrSwapchain.xrDesc.height;
        const XrRect2Di& r = subImage.imageRect;
        source.rect = {r.offset.x, r.offset.y, r.offset.x + r.extent.width, r.offset.y + r.extent.height};
        source.bottomUp = isOpenGLSession();
        return true;
    }

    // NewLink: replaces the LibOVR layer submission. The layers are drawn in order into the eye pictures handed to the
    // server, with the head pose (and its tracking time) handed out for this display time. The eyes are those of the
    // first projection layer; a frame of quad layers only (a loading screen) uses the headset's own.
    void OpenXrRuntime::composeFrame(const XrFrameEndInfo& frameEndInfo) {
        const XrTime displayTime = frameEndInfo.displayTime;

        // What the server asks for now: it may have restarted with other settings since the session began.
        nlr::Headset headset = m_headset;
        m_server.GetHeadset(&headset);

        const XrCompositionLayerProjection* baseProjection = nullptr;
        for (uint32_t i = 0; i < frameEndInfo.layerCount && !baseProjection; i++) {
            if (frameEndInfo.layers[i]->type == XR_TYPE_COMPOSITION_LAYER_PROJECTION) {
                baseProjection = reinterpret_cast<const XrCompositionLayerProjection*>(frameEndInfo.layers[i]);
            }
        }

        // The eyes: pose in the origin space, FOV.
        XrPosef eyePose[xr::StereoView::Count];
        XrFovf eyeFov[xr::StereoView::Count];
        if (baseProjection) {
            XrPosef spaceToOrigin = Pose::Identity();
            locateSpace(*(Space*)baseProjection->space, *m_originSpace, displayTime, spaceToOrigin);
            for (uint32_t e = 0; e < xr::StereoView::Count; e++) {
                eyePose[e] = Pose::Multiply(baseProjection->views[e].pose, spaceToOrigin);
                eyeFov[e] = baseProjection->views[e].fov;
            }
        } else {
            XrPosef head = Pose::Identity();
            locateSpace(*m_viewSpace, *m_originSpace, displayTime, head);
            for (uint32_t e = 0; e < xr::StereoView::Count; e++) {
                eyePose[e] = Pose::Multiply(m_cachedEyeOffset[e], head);
                eyeFov[e] = m_cachedEyeFov[e];
            }
        }

        // The picture goes out with the head pose it was rendered from, which the headset corrects it from, and the time
        // of the tracking sample that pose is (see getHmdPose()). An application may have asked for the pose several
        // times for this frame, and got a newer sample each time: only the pose it submits tells which one it used.
        // From the middle of the eyes, which an application's own eye distance, or none, does not move.
        XrPosef renderPose = Pose::Multiply(Pose::Invert(m_cachedEyeOffset[0]), eyePose[0]);
        const XrVector3f middle = (m_cachedEyeOffset[0].position + m_cachedEyeOffset[1].position) * 0.5f;
        renderPose.position = {};
        renderPose.position = (eyePose[0].position + eyePose[1].position) * 0.5f -
                              Pose::Multiply(Pose::Translation(middle), renderPose).position;
        float headPose[7];
        xrPoseToNlPose(renderPose, headPose);
        int64_t poseTime = 0;
        {
            std::unique_lock lock(m_viewSamplesMutex);
            float nearest = FLT_MAX;
            for (auto it = m_viewSamples.rbegin(); it != m_viewSamples.rend(); ++it) {
                const XrQuaternionf &a = it->pose.orientation, &b = renderPose.orientation;
                const float distance = Length(it->pose.position - renderPose.position) + 1 -
                                       std::abs(a.x * b.x + a.y * b.y + a.z * b.z + a.w * b.w);
                if (distance < nearest) {
                    nearest = distance;
                    poseTime = it->poseTime;
                }
            }
        }

        // The application's rendering of this frame before the composition.
        serializeAppFrame();

        const ServerLink::EyePicture* pictures;
        const bool drawn = m_server.BeginFrame(m_submissionDevice.Get(), headset.encode_size, &pictures);
        for (uint32_t e = 0; drawn && e < xr::StereoView::Count; e++) {
            Compositor::Target target{pictures[e].luma.Get(), pictures[e].chroma.Get(), headset.encode_size};
            target.warp = nlp::EdgeWarp::Make(
                headset.warp_center, headset.warp_edge, float(headset.encode_size) / headset.width);
            target.warpCenter = target.warp.Align(0.5f, headset.width);
            m_compositor.BeginEye(target);
            const DirectX::XMMATRIX viewProjection =
                LoadInvertedXrPose(eyePose[e]) * ComposeProjectionMatrix(eyeFov[e], NearFar{0.05f, 1000.f});
            for (uint32_t i = 0; i < frameEndInfo.layerCount; i++) {
                const XrCompositionLayerBaseHeader* layer = frameEndInfo.layers[i];
                Compositor::Alpha alpha = Compositor::Alpha::Opaque;
                if (layer->layerFlags & XR_COMPOSITION_LAYER_BLEND_TEXTURE_SOURCE_ALPHA_BIT) {
                    alpha = (layer->layerFlags & XR_COMPOSITION_LAYER_UNPREMULTIPLIED_ALPHA_BIT)
                                ? Compositor::Alpha::Unpremultiplied
                                : Compositor::Alpha::Premultiplied;
                }

                Compositor::Source source;
                if (layer->type == XR_TYPE_COMPOSITION_LAYER_PROJECTION) {
                    // shortcut: every projection layer is drawn over the whole picture, as if it had the eyes of the
                    // first one; reproject it when a game sends several from different poses.
                    const auto& proj = *reinterpret_cast<const XrCompositionLayerProjection*>(layer);
                    if (getLayerSource(proj.views[e].subImage, source)) {
                        m_compositor.DrawFullscreen(source, alpha);
                    }
                } else if (layer->type == XR_TYPE_COMPOSITION_LAYER_QUAD) {
                    const auto& quad = *reinterpret_cast<const XrCompositionLayerQuad*>(layer);
                    if ((quad.eyeVisibility == XR_EYE_VISIBILITY_LEFT && e != xr::StereoView::Left) ||
                        (quad.eyeVisibility == XR_EYE_VISIBILITY_RIGHT && e != xr::StereoView::Right)) {
                        continue;
                    }
                    XrPosef spaceToOrigin = Pose::Identity();
                    const auto flags = locateSpace(*(Space*)quad.space, *m_originSpace, displayTime, spaceToOrigin);
                    if (!(flags & XR_SPACE_LOCATION_ORIENTATION_VALID_BIT) || !getLayerSource(quad.subImage, source)) {
                        continue;
                    }
                    const DirectX::XMMATRIX world = DirectX::XMMatrixScaling(quad.size.width, quad.size.height, 1) *
                                                    LoadXrPose(Pose::Multiply(quad.pose, spaceToOrigin));
                    m_compositor.DrawQuad(source, alpha, world * viewProjection);
                }
            }
            m_compositor.EndEye();
        }

        // The server hears of the picture when the GPU has finished it (see gpuWatchLoop()).
        GpuFrame frame{++m_gpuFenceValue};
        CHECK_HRCMD(m_submissionContext->Signal(m_gpuFence.Get(), frame.fenceValue));
        if (drawn) {
            frame.picture = m_server.EndFrame(eyeFov, headPose, poseTime);
            m_submittedFrames++;
        } else {
            m_droppedFrames++;
        }
        m_submissionContext->Flush();
        m_gpuPacer.Submitted(m_frameBegun, nowXrTime());
        m_gpuFrames.push_back(frame);
        SetEvent(m_gpuSubmitted);
    }

    void OpenXrRuntime::startGpuWatch() {
        CHECK_HRCMD(m_submissionDevice->CreateFence(
            0, D3D11_FENCE_FLAG_NONE, IID_PPV_ARGS(m_gpuFence.ReleaseAndGetAddressOf())));
        m_gpuFenceValue = 0;
        m_gpuFrames.clear();
        m_gpuPacer = {};
        if (!m_gpuSubmitted) {
            m_gpuSubmitted = CreateEventW(nullptr, FALSE, FALSE, nullptr);
            m_gpuFinished = CreateEventW(nullptr, FALSE, FALSE, nullptr);
            m_gpuReached = CreateEventW(nullptr, FALSE, FALSE, nullptr);
            // The precise kind needs Windows 10 1803.
            m_gpuTimer = CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
            if (!m_gpuTimer) {
                m_gpuTimer = CreateWaitableTimerW(nullptr, FALSE, nullptr);
            }
        }
        m_gpuWatchStop = false;
        m_gpuWatch = std::thread([this] { gpuWatchLoop(); });
    }

    // Without m_frameMutex: at the end of the process, a thread that Windows stopped may still own it.
    void OpenXrRuntime::stopGpuWatch() {
        if (m_gpuWatch.joinable()) {
            m_gpuWatchStop = true;
            SetEvent(m_gpuSubmitted);
            m_gpuWatch.join();
        }
        m_gpuFence.Reset();
    }

    // Announces each picture to the server as soon as the GPU has finished it, and tells the pacer.
    void OpenXrRuntime::gpuWatchLoop() {
        newlink::SetStreamingThread(THREAD_PRIORITY_TIME_CRITICAL, L"NewLink GPU watch");
        while (!m_gpuWatchStop) {
            GpuFrame frame{};
            {
                std::unique_lock lock(m_frameMutex);
                if (!m_gpuFrames.empty()) {
                    frame = m_gpuFrames.front();
                }
            }
            if (!frame.fenceValue) {
                WaitForSingleObject(m_gpuSubmitted, INFINITE);
                continue;
            }
            // At most a second: a lost device never gets there. The event may still come from an earlier picture that
            // took longer than that.
            const ULONGLONG giveUp = GetTickCount64() + 1000;
            if (SUCCEEDED(m_gpuFence->SetEventOnCompletion(frame.fenceValue, m_gpuReached))) {
                for (ULONGLONG t; m_gpuFence->GetCompletedValue() < frame.fenceValue && (t = GetTickCount64()) < giveUp;) {
                    WaitForSingleObject(m_gpuReached, (DWORD)(giveUp - t));
                }
            }
            const int64_t now = nowXrTime();
            if (frame.picture) {
                m_server.Announce(frame.picture);
            }
            {
                std::unique_lock lock(m_frameMutex);
                m_gpuFrames.pop_front();
                m_gpuPacer.Finished(now);
            }
            SetEvent(m_gpuFinished);
        }
    }

    // Holds the application back while it is ahead of the GPU (see gpu_pacer.h).
    void OpenXrRuntime::waitForGpu(std::unique_lock<std::mutex>& lock) {
        const int64_t giveUp = nowXrTime() + 500'000'000;   // a GPU that hangs must not hang the application here
        while (true) {
            const int64_t now = nowXrTime();
            const int64_t start = std::min(m_gpuPacer.NextStart(m_frameBegun != m_frameCompleted), giveUp);
            if (start <= now) {
                break;
            }
            lock.unlock();
            LARGE_INTEGER due;
            due.QuadPart = -(start - now) / 100;   // from now, in 100 ns
            SetWaitableTimer(m_gpuTimer, &due, 0, nullptr, nullptr, FALSE);
            const HANDLE events[] = {m_gpuFinished, m_gpuTimer};
            WaitForMultipleObjects(2, events, FALSE, INFINITE);
            lock.lock();
        }
    }

} // namespace newlink_openxr
