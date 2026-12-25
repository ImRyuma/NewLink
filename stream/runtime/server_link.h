// NewLink OpenXR runtime: the link to the NewLink server (nl_runtime.h shared memory). Takes the place VDXR's LibOVR
// calls had; its shape follows the IDriver interface of VDXR's OVRNull (system description, poses, inputs, frame
// submission, vibration). Any thread may call it; BeginFrame() to EndFrame(), one at a time.
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "pch.h"

namespace newlink_openxr {

    class ServerLink {
      public:
        ~ServerLink();

        // Maps the server's shared memory (again if the server restarted). false: no NewLink server is running.
        bool Open();
        void Close();

        // The server runs and has a headset connected.
        bool IsConnected() const;
        bool GetHeadset(nlr::Headset* headset) const;
        bool GetTracking(nlp::Tracking* tracking) const;
        bool GetExtraInputs(nlp::ExtraInputs* extra) const;
        bool GetHands(nlp::Hands* hands) const;
        bool GetGaze(nlp::Gaze* gaze) const;
        // Asks the server for hand joints or eye gaze (nlp::TrackingFlags; the headset sends them only when asked).
        void WantTracking(uint32_t flags);
        // Waits for the headset's next tracking sample (one per headset frame). false: none within the time.
        bool WaitForTracking(DWORD timeoutMs) const;

        // What an eye picture (an NV12 texture) is drawn through: its brightness plane (R8_UNORM), and its colour plane
        // (R8G8_UNORM), which has half the size.
        struct EyePicture {
            ComPtr<ID3D11RenderTargetView> luma, chroma;
        };

        // Takes the next slot (both eyes' pictures, size x size, on device: the compositor's device, on the server's
        // adapter) to draw into. false: no headset, no slot free (the frame is dropped) or the textures could not be
        // created.
        bool BeginFrame(ID3D11Device* device, UINT size, const EyePicture** eyes);
        // Hands the slot taken by BeginFrame() to the server, with the FOV and head pose the pictures were drawn for. The
        // drawing must have been queued on the device's immediate context before: this flushes it. Returns what to
        // Announce() once the GPU has finished drawing.
        uint64_t EndFrame(const XrFovf fov[2], const float headPose[7], int64_t poseTime);
        void Announce(uint64_t picture);
        // Drops the shared textures (end of the session).
        void ReleaseTextures();

        // Starts (amplitude > 0) or stops a vibration of one controller.
        void SetVibration(int side, float amplitude, float durationSeconds, float frequency);
        // Touch Pro's trigger or thumb motor (nlp::HapticMotor).
        void SetLocalVibration(int side, uint8_t motor, float amplitude, float durationSeconds, float frequency);

      private:
        bool EnsureTextures(ID3D11Device* device, UINT size);
        bool TryAcquire(int slot);
        bool m_abandoned{false};   // TryAcquire() met a texture that a killed server still held
        ULONGLONG m_failedAt{0};   // when the textures could not be created
        bool Alive() const;      // with m_mapMutex held
        bool Connected() const;  // with m_mapMutex held
        void Unmap();            // with m_mapMutex held, exclusively

        // The server's shared memory goes away and comes back with it, while the game's threads use it.
        mutable std::shared_mutex m_mapMutex;
        HANDLE m_mapping{nullptr};
        nlr::Shared* m_shared{nullptr};
        uint32_t m_wantedTracking{0};
        // The server's events: named, a server that comes back finds them again.
        HANDLE m_trackingEvent{nullptr}, m_frameEvent{nullptr};

        struct SlotTextures {
            EyePicture eyes[2];
            ComPtr<IDXGIKeyedMutex> mutex[2];
            HANDLE handle[2]{};
        };
        SlotTextures m_slots[nlr::kSlots];
        ComPtr<ID3D11Device> m_device;
        UINT m_size{0};
        int m_lastSlot{-1};
        int m_pendingSlot{-1};
        uint64_t m_frame{0};
    };

} // namespace newlink_openxr
