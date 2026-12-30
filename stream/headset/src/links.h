// The ways to the PC other than Wi-Fi at home (java/.../Links.java), and Android's installer (java/.../Update.java).
#pragma once
#include <jni.h>
#include <netinet/in.h>

#include <cstdint>
#include <string>
#include <vector>

namespace links {

void Init(JavaVM* vm, jobject activity);   // the first call finds the Java classes
// Android's USB network sharing screen: whether the headset has it, and opens it with `open`.
bool UsbSharing(JNIEnv* env, jobject activity, bool open);
// Whether Android lets this app ask for installs; opens its setting for that otherwise.
bool MayInstall(JNIEnv* env, jobject activity);
void InstallUpdate(JNIEnv* env, jobject activity, const std::string& path);   // checks the APK, then the user confirms
int InstallState();   // UpdateState (control.h)
// From any thread. Connections to a PC over the Internet, handed to this app's own ports as if the PC were near.
void StartRemote(const std::string& host, uint16_t port, const uint8_t id[16], const uint8_t key[32], const uint8_t fingerprint[32]);
void StopRemote();
// Calls a PC at an address the user typed, to recognise it or pair with it (RemoteCall.java, which describes the state);
// an empty host stops. paired: 16 bytes of PC id and 32 of key for each PC known.
void StartCall(const std::string& host, uint16_t port, const uint8_t id[16], const std::string& name, const std::vector<uint8_t>& paired);
std::string CallState();
// The nlc::Link of a peer: a wired network of the headset (USB sharing, Ethernet adapter), the PC's own Wi-Fi, another
// Wi-Fi, or this headset itself (a remote connection).
bool IsLocal(const std::string& host);
int LinkOf(in_addr peer);

}  // namespace links
