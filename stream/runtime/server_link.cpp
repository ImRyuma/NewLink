// NewLink OpenXR runtime: the link to the NewLink server (see server_link.h and nl_runtime.h).
// SPDX-License-Identifier: GPL-3.0-or-later
#include "pch.h"

#include "log.h"
#include "server_link.h"

namespace newlink_openxr {

    using namespace newlink_openxr::log;

    ServerLink::~ServerLink() {
        Close();
        for (HANDLE event : {m_trackingEvent, m_frameEvent}) {
            if (event) {
                CloseHandle(event);
            }
        }
    }

    bool ServerLink::Alive() const {
        return m_shared && nlr::ServerAlive(m_shared);
    }

    bool ServerLink::Connected() const {
        return Alive() && m_shared->connected.load(std::memory_order_acquire);
    }

    bool ServerLink::Open() {
        {
            std::shared_lock lock(m_mapMutex);
            if (Alive()) {
                return true;
            }
        }
        std::unique_lock lock(m_mapMutex);
        Unmap();
        m_mapping = OpenFileMappingW(FILE_MAP_READ | FILE_MAP_WRITE, FALSE, nlr::kShmName);
        if (!m_mapping) {
            return false;
        }
        m_shared = static_cast<nlr::Shared*>(MapViewOfFile(m_mapping, FILE_MAP_READ | FILE_MAP_WRITE, 0, 0, sizeof(nlr::Shared)));
        if (!Alive()) {
            Unmap();
            return false;
        }
        if (!m_trackingEvent) {
            m_trackingEvent = OpenEventW(SYNCHRONIZE, FALSE, nlr::kTrackingEvent);
        }
        if (!m_frameEvent) {
            m_frameEvent = OpenEventW(EVENT_MODIFY_STATE, FALSE, nlr::kFrameEvent);
        }
        m_shared->client_pid.store(GetCurrentProcessId());
        m_shared->wanted_tracking.store(m_wantedTracking);
        Log("NewLink server found (pid %u)\n", m_shared->server_pid.load());
        return true;
    }

    void ServerLink::Close() {
        std::unique_lock lock(m_mapMutex);
        Unmap();
    }

    void ServerLink::Unmap() {
        if (m_shared) {
            m_shared->client_pid.store(0);
            m_shared->wanted_tracking.store(0);
            UnmapViewOfFile(m_shared);
            m_shared = nullptr;
        }
        if (m_mapping) {
            CloseHandle(m_mapping);
            m_mapping = nullptr;
        }
    }

    bool ServerLink::IsConnected() const {
        std::shared_lock lock(m_mapMutex);
        return Connected();
    }

    bool ServerLink::GetHeadset(nlr::Headset* headset) const {
        std::shared_lock lock(m_mapMutex);
        return Connected() && m_shared->headset.Read(headset);
    }

    bool ServerLink::GetTracking(nlp::Tracking* tracking) const {
        std::shared_lock lock(m_mapMutex);
        return Connected() && m_shared->tracking.Read(tracking);
    }

    bool ServerLink::GetExtraInputs(nlp::ExtraInputs* extra) const {
        std::shared_lock lock(m_mapMutex);
        return Connected() && m_shared->extra.Read(extra);
    }

    bool ServerLink::GetHands(nlp::Hands* hands) const {
        std::shared_lock lock(m_mapMutex);
        return Connected() && m_shared->hands.Read(hands);
    }

    bool ServerLink::GetGaze(nlp::Gaze* gaze) const {
        std::shared_lock lock(m_mapMutex);
        return Connected() && m_shared->gaze.Read(gaze);
    }

    void ServerLink::WantTracking(uint32_t flags) {
        std::unique_lock lock(m_mapMutex);
        m_wantedTracking = flags;
        if (m_shared) {
            m_shared->wanted_tracking.store(flags);
        }
    }

    bool ServerLink::WaitForTracking(DWORD timeoutMs) const {
        return m_trackingEvent && WaitForSingleObject(m_trackingEvent, timeoutMs) == WAIT_OBJECT_0;
    }

    void ServerLink::SetVibration(int side, float amplitude, float durationSeconds, float frequency) {
        std::shared_lock lock(m_mapMutex);
        if (!m_shared || side < 0 || side > 1) {
            return;
        }
        nlp::Haptics h{};
        h.hand = uint8_t(side);
        h.amplitude = std::clamp(amplitude, 0.f, 1.f);
        h.duration_s = durationSeconds;
        h.frequency = frequency;
        m_shared->haptics[side].Write(h);
    }

    void ServerLink::SetLocalVibration(
        int side, uint8_t motor, float amplitude, float durationSeconds, float frequency) {
        std::shared_lock lock(m_mapMutex);
        if (!m_shared || side < 0 || side > 1 || motor >= nlp::kMotorCount) {
            return;
        }
        nlp::LocalHaptics h{};
        h.hand = uint8_t(side);
        h.motor = motor;
        h.amplitude = std::clamp(amplitude, 0.f, 1.f);
        h.duration_s = durationSeconds;
        h.frequency = frequency;
        m_shared->local_haptics[side][motor].Write(h);
    }

    void ServerLink::ReleaseTextures() {
        for (auto& slot : m_slots) {
            slot = {};
        }
        m_device.Reset();
        m_size = 0;
        m_lastSlot = -1;
        m_pendingSlot = -1;
    }

    bool ServerLink::EnsureTextures(ID3D11Device* device, UINT size) {
        if (m_device.Get() == device && m_size == size) {
            // Could not be created (video memory full while a level loads): not tried again at every frame.
            if (m_slots[0].mutex[0] || GetTickCount64() - m_failedAt < 3000) {
                return !!m_slots[0].mutex[0];
            }
        }
        ReleaseTextures();
        m_device = device;
        m_size = size;
        // shortcut: NV12 textures shared with a keyed mutex (D3D11_FEATURE_DATA_D3D11_OPTIONS4::
        // ExtendedNV12SharedTextureSupported) are asked of every GPU, as OBS does with those of NVIDIA, AMD and Intel;
        // give the server two plain textures (R8, R8G8) to copy from if one turns up without them.
        D3D11_TEXTURE2D_DESC desc{};
        desc.Width = desc.Height = size;
        desc.MipLevels = desc.ArraySize = 1;
        desc.Format = DXGI_FORMAT_NV12;
        desc.SampleDesc.Count = 1;
        desc.Usage = D3D11_USAGE_DEFAULT;
        desc.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;
        desc.MiscFlags = D3D11_RESOURCE_MISC_SHARED_KEYEDMUTEX;
        const CD3D11_RENDER_TARGET_VIEW_DESC luma(D3D11_RTV_DIMENSION_TEXTURE2D, DXGI_FORMAT_R8_UNORM);
        const CD3D11_RENDER_TARGET_VIEW_DESC chroma(D3D11_RTV_DIMENSION_TEXTURE2D, DXGI_FORMAT_R8G8_UNORM);
        for (auto& slot : m_slots) {
            for (int eye = 0; eye < 2; eye++) {
                ComPtr<ID3D11Texture2D> texture;
                ComPtr<IDXGIResource> resource;
                HRESULT hr = device->CreateTexture2D(&desc, nullptr, &texture);
                if (SUCCEEDED(hr)) hr = device->CreateRenderTargetView(texture.Get(), &luma, &slot.eyes[eye].luma);
                if (SUCCEEDED(hr)) hr = device->CreateRenderTargetView(texture.Get(), &chroma, &slot.eyes[eye].chroma);
                if (SUCCEEDED(hr)) hr = texture.As(&resource);
                if (SUCCEEDED(hr)) hr = resource->GetSharedHandle(&slot.handle[eye]);
                if (SUCCEEDED(hr)) hr = texture.As(&slot.mutex[eye]);
                if (FAILED(hr)) {
                    ErrorLog("Failed to create the shared eye textures (NV12, %ux%u): 0x%08x\n", size, size, hr);
                    for (auto& s : m_slots) {
                        s = {};
                    }
                    m_failedAt = GetTickCount64();
                    return false;
                }
            }
        }
        Log("Eye pictures: %ux%u\n", size, size);
        return true;
    }

    // Takes both mutexes of a slot without waiting: free, or ready but not taken by the server yet (the server only
    // wants the latest picture, so an untaken one is overwritten).
    bool ServerLink::TryAcquire(int s) {
        // Each eye's mutex on its own, with either key: a server that left in the middle of taking a slot may leave
        // the two eyes with different keys.
        SlotTextures& slot = m_slots[s];
        UINT64 got[2];
        for (int eye = 0; eye < 2; eye++) {
            bool acquired = false;
            for (const UINT64 key : {nlr::kKeyFree, nlr::kKeyReady}) {
                // WAIT_TIMEOUT is a success code: only S_OK (or an abandoned mutex) means acquired.
                const HRESULT hr = slot.mutex[eye]->AcquireSync(key, 0);
                if (hr == S_OK || hr == WAIT_ABANDONED) {
                    m_abandoned |= hr == WAIT_ABANDONED;
                    got[eye] = key;
                    acquired = true;
                    break;
                }
            }
            if (!acquired) {
                if (eye == 1) {
                    slot.mutex[0]->ReleaseSync(got[0]);
                }
                return false;
            }
        }
        return true;
    }

    bool ServerLink::BeginFrame(ID3D11Device* device, UINT size, const EyePicture** eyes) {
        if (!IsConnected() || !EnsureTextures(device, size)) {
            return false;
        }
        const auto pick = [&] { return nlr::PickSlot(m_lastSlot, [&](int i) { return TryAcquire(i); }); };
        int s = pick();
        if (m_abandoned) {
            // A server killed while it encoded a picture leaves its textures unusable for good: make new ones.
            Log("The server left without giving its picture back\n");
            m_abandoned = false;
            ReleaseTextures();
            if (!EnsureTextures(device, size)) {
                return false;
            }
            s = pick();
        }
        if (s < 0) {
            return false;
        }
        m_pendingSlot = s;
        *eyes = m_slots[s].eyes;
        return true;
    }

    uint64_t ServerLink::EndFrame(const XrFovf fov[2], const float headPose[7], int64_t poseTime) {
        const int s = m_pendingSlot;
        SlotTextures& textures = m_slots[s];
        {
            std::shared_lock lock(m_mapMutex);
            if (m_shared) {
                nlr::Slot& slot = m_shared->slots[s];
                for (int eye = 0; eye < 2; eye++) {
                    slot.texture[eye] = (uint64_t)(uintptr_t)textures.handle[eye];
                    slot.fov[eye][0] = std::tan(fov[eye].angleLeft);
                    slot.fov[eye][1] = std::tan(fov[eye].angleRight);
                    slot.fov[eye][2] = std::tan(fov[eye].angleUp);
                    slot.fov[eye][3] = std::tan(fov[eye].angleDown);
                }
                slot.frame = ++m_frame;
                std::memcpy(slot.pose, headPose, sizeof(slot.pose));
                slot.pose_time = poseTime;
                slot.size = m_size;
            }
        }
        textures.mutex[1]->ReleaseSync(nlr::kKeyReady);
        textures.mutex[0]->ReleaseSync(nlr::kKeyReady);
        m_lastSlot = s;
        m_pendingSlot = -1;
        return nlr::PackLatest(m_frame, s);
    }

    void ServerLink::Announce(uint64_t picture) {
        std::shared_lock lock(m_mapMutex);
        if (m_shared) {
            m_shared->latest.store(picture, std::memory_order_release);
            SetEvent(m_frameEvent);
        }
    }

} // namespace newlink_openxr
