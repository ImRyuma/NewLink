#include "links.h"

#include "control.h"

#include <android/log.h>
#include <arpa/inet.h>
#include <ifaddrs.h>
#include <net/if.h>

#include <cstring>

#define LOGE(...) __android_log_print(ANDROID_LOG_ERROR, "NewLink", __VA_ARGS__)

namespace links {
namespace {

bool Wired(in_addr from);
JavaVM* g_vm = nullptr;
jclass g_class = nullptr, g_update = nullptr;

bool Failed(JNIEnv* e, const char* what) {
  if (!e->ExceptionCheck()) return false;
  e->ExceptionDescribe();
  e->ExceptionClear();
  LOGE("links: %s failed", what);
  return true;
}

// The calling thread's environment, attached for the call when it was not.
struct Env {
  JNIEnv* e = nullptr;
  bool attached = false;
  Env() {
    if (g_vm && g_class && g_vm->GetEnv(reinterpret_cast<void**>(&e), JNI_VERSION_1_6) == JNI_EDETACHED)
      attached = g_vm->AttachCurrentThread(&e, nullptr) == JNI_OK;
  }
  ~Env() { if (attached) g_vm->DetachCurrentThread(); }
};

jbyteArray Bytes(JNIEnv* e, const uint8_t* p, int n) {
  jbyteArray a = e->NewByteArray(n);
  e->SetByteArrayRegion(a, 0, n, reinterpret_cast<const jbyte*>(p));
  return a;
}

}  // namespace

void Init(JavaVM* vm, jobject activity) {
  if (g_class) return;
  g_vm = vm;
  JNIEnv* e = nullptr;
  if (vm->GetEnv(reinterpret_cast<void**>(&e), JNI_VERSION_1_6) != JNI_OK) return;
  // Through the app's class loader: FindClass on a native thread only knows the system's classes.
  jclass ac = e->GetObjectClass(activity);
  jobject loader = e->CallObjectMethod(activity, e->GetMethodID(ac, "getClassLoader", "()Ljava/lang/ClassLoader;"));
  if (Failed(e, "class loader")) return;
  for (auto [name, out] : {std::pair{"io.github.imryuma.newlink.Update", &g_update}, {"io.github.imryuma.newlink.Links", &g_class}}) {
    jobject c = e->CallObjectMethod(loader, e->GetMethodID(e->GetObjectClass(loader), "loadClass", "(Ljava/lang/String;)Ljava/lang/Class;"),
                                    e->NewStringUTF(name));
    if (Failed(e, name)) continue;
    *out = static_cast<jclass>(e->NewGlobalRef(c));
  }
}

bool MayInstall(JNIEnv* e, jobject activity) {
  if (!g_update) return false;
  const bool ok = e->CallStaticBooleanMethod(g_update, e->GetStaticMethodID(g_update, "allowed", "(Landroid/app/Activity;)Z"), activity);
  return !Failed(e, "install permission") && ok;
}

void InstallUpdate(JNIEnv* e, jobject activity, const std::string& path) {
  if (!g_update) return;
  jstring p = e->NewStringUTF(path.c_str());
  e->CallStaticVoidMethod(g_update, e->GetStaticMethodID(g_update, "install", "(Landroid/app/Activity;Ljava/lang/String;)V"), activity, p);
  Failed(e, "update");
  e->DeleteLocalRef(p);
}

int InstallState() {
  Env env;
  if (!env.e || !g_update) return kUpdateFailed;
  const int state = env.e->CallStaticIntMethod(g_update, env.e->GetStaticMethodID(g_update, "state", "()I"));
  return Failed(env.e, "update state") ? int(kUpdateFailed) : state;
}

bool UsbSharing(JNIEnv* e, jobject activity, bool open) {
  if (!g_class) return false;
  const bool ok = e->CallStaticBooleanMethod(g_class, e->GetStaticMethodID(g_class, "usbSharing", "(Landroid/app/Activity;Z)Z"),
                                             activity, jboolean(open));
  return !Failed(e, "USB sharing") && ok;
}

void StartRemote(const std::string& host, uint16_t port, const uint8_t id[16], const uint8_t key[32], const uint8_t fingerprint[32]) {
  Env env;
  if (!env.e) return;
  env.e->PushLocalFrame(8);
  env.e->CallStaticVoidMethod(g_class, env.e->GetStaticMethodID(g_class, "startRemote", "(Ljava/lang/String;I[B[B[B)V"),
                              env.e->NewStringUTF(host.c_str()), jint(port), Bytes(env.e, id, 16), Bytes(env.e, key, 32), Bytes(env.e, fingerprint, 32));
  Failed(env.e, "remote connection");
  env.e->PopLocalFrame(nullptr);
}

void StopRemote() {
  Env env;
  if (!env.e) return;
  env.e->CallStaticVoidMethod(g_class, env.e->GetStaticMethodID(g_class, "stopRemote", "()V"));
  Failed(env.e, "closing the remote connection");
}

void StartCall(const std::string& host, uint16_t port, const uint8_t id[16], const std::string& name, const std::vector<uint8_t>& paired) {
  Env env;
  if (!env.e) return;
  env.e->PushLocalFrame(8);
  env.e->CallStaticVoidMethod(g_class, env.e->GetStaticMethodID(g_class, "startCall", "(Ljava/lang/String;I[BLjava/lang/String;[B)V"),
                              host.empty() ? nullptr : env.e->NewStringUTF(host.c_str()), jint(port), Bytes(env.e, id, 16),
                              env.e->NewStringUTF(name.c_str()), Bytes(env.e, paired.data(), int(paired.size())));
  Failed(env.e, "call to an address");
  env.e->PopLocalFrame(nullptr);
}

std::string CallState() {
  Env env;
  if (!env.e) return "";
  std::string out;
  env.e->PushLocalFrame(8);
  auto s = static_cast<jstring>(env.e->CallStaticObjectMethod(g_class, env.e->GetStaticMethodID(g_class, "callState", "()Ljava/lang/String;")));
  if (!Failed(env.e, "call state") && s) {
    const char* c = env.e->GetStringUTFChars(s, nullptr);
    if (c) { out = c; env.e->ReleaseStringUTFChars(s, c); }
  }
  env.e->PopLocalFrame(nullptr);
  return out;
}

bool IsLocal(const std::string& host) {
  in_addr ip{};
  if (inet_pton(AF_INET, host.c_str(), &ip) != 1) return false;
  const uint32_t a = ntohl(ip.s_addr);
  return a >> 24 == 10 || a >> 20 == 0xAC1 || a >> 16 == 0xC0A8;
}

int LinkOf(in_addr peer) {
  const uint32_t a = ntohl(peer.s_addr);
  if (a >> 24 == 127) return nlc::kLinkInternet;
  if (Wired(peer)) return nlc::kLinkUsb;
  return a >> 8 == 0xC0A889 ? nlc::kLinkHotspot : nlc::kLinkWifi;   // 192.168.137.x: Windows' mobile hotspot
}

namespace {
bool Wired(in_addr from) {
  ifaddrs* all = nullptr;
  if (getifaddrs(&all) != 0) return false;
  bool wired = false;
  for (ifaddrs* i = all; i && !wired; i = i->ifa_next) {
    if (!i->ifa_addr || !i->ifa_netmask || i->ifa_addr->sa_family != AF_INET || !(i->ifa_flags & IFF_UP)) continue;
    bool cable = false;
    for (const char* n : {"rndis", "usb", "ncm", "eth"}) cable |= std::strncmp(i->ifa_name, n, std::strlen(n)) == 0;
    const in_addr_t mask = reinterpret_cast<sockaddr_in*>(i->ifa_netmask)->sin_addr.s_addr;
    wired = cable && mask && (reinterpret_cast<sockaddr_in*>(i->ifa_addr)->sin_addr.s_addr & mask) == (from.s_addr & mask);
  }
  freeifaddrs(all);
  return wired;
}
}  // namespace

}  // namespace links
