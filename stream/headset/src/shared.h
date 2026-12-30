// What the NewLink headset app's two activities share. The app is a floating window in the PICO home
// (android.app.NativeActivity, window_app.cpp: PC list, home screen, the PC's desktop) and an immersive activity for
// the SteamVR stream (StreamActivity, main.cpp). Both run in one process and share its control channel.
#pragma once
#include <android_native_app_glue.h>

#include <jni.h>

#include <atomic>
#include <initializer_list>
#include <string>

#include "control.h"
#include "../../src/nl_protocol.h"

// Headset app version, sent in the capabilities: keep in step with AndroidManifest.xml.
constexpr const char* kAppVersionName = "0.1.63";
constexpr uint16_t kAppVersionCode = 64;
// Codecs the decoder takes (bit 1 << nlp::Codec).
constexpr uint32_t kDecoderCodecs = (1u << nlp::kH264) | (1u << nlp::kHevc);
// What this app does with the NewLink stream (Capabilities::features, high bits).
constexpr uint64_t kAppFeatures = nlc::kFeatEdgeWarp | nlc::kFeatColorModes | nlc::kFeatAudioOut |
                                  nlc::kFeatMicrophone | nlc::kFeatSharpen | nlc::kFeatSaturation |
                                  nlc::kFeatAudioSettings | nlc::kFeatAppUpdate;

// The control channel (PC list, connection to the chosen PC, launch requests), started once for the process.
Control& SharedControl();
void StartSharedControl(const std::string& files_dir, const std::string& headset_name);
// True where the app has no floating window and its home is the VR view: HTC VIVE, whose 2D shell gives the window
// no controller input (and froze an XR Elite). `setprop debug.newlink.vr_home 1` tries it on another headset.
bool VrHome();
// Set by the VR view when it leaves "Big screen": the window shows the desktop again.
std::atomic<bool>& DesktopBackToWindow();

// Capabilities: the immersive activity reads the OpenXR ones and keeps them in the app's files, so that the window,
// which has no OpenXR session, can send them too. Basic: what is known without OpenXR.
void BasicCapabilities(nlc::Capabilities* c);
bool LoadCapabilities(const std::string& files_dir, nlc::Capabilities* c);
void SaveCapabilities(const std::string& files_dir, const nlc::Capabilities& c);

// Android permissions through JNI (a native activity has no Java code of its own).
constexpr const char* kMicPermission = "android.permission.RECORD_AUDIO";
bool HasPermission(JNIEnv* env, jobject activity, const char* name);
// Asks for those of `names` not granted yet, in one request (the headset shows one dialog after the other).
void RequestPermissions(JNIEnv* env, jobject activity, std::initializer_list<const char*> names);

// The update of this app (Control::Snapshot::update), once a frame: `asked` when the user pressed its button. Hands an APK
// that arrived to Android's installer and follows its answer.
void FollowUpdate(JNIEnv* env, jobject activity, const Control::Snapshot& s, bool asked);

// Starts recording the headset microphone for the PC (kMicrophone, mono 10 ms blocks, numbered with *seq), while the
// PC asks for it (StreamConfig kMicToPc). muted (may be null): silence instead. voice: Microphone::Start's.
class Microphone;
class Net;
bool StartMicToPc(Microphone& mic, Net& net, uint32_t* seq, const std::atomic<bool>* muted, bool voice);

// The window's entry point (android_main calls it for the floating window).
void RunWindowApp(android_app* app);
