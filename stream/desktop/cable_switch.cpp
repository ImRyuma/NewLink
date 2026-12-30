// Enables or disables VB-Audio Virtual Cable as Windows' Sound control panel does (src/service/audio-cable.js decides
// when). Windows documents no way to do it: this is the control panel's own interface, IPolicyConfig, unchanged since
// Windows 7. Its audio service applies the change for any user, without administrator rights.
// SPDX-License-Identifier: GPL-3.0-or-later
#include "cable_switch.h"

#include <windows.h>
#include <mmdeviceapi.h>
#include <propsys.h>
#include <functiondiscoverykeys_devpkey.h>
#include <wrl/client.h>

#include <algorithm>
#include <cstdio>
#include <cwchar>

using Microsoft::WRL::ComPtr;

namespace {

// Only the last two are called; the others keep their places in the table.
struct __declspec(uuid("f8679f50-850a-41cf-9c72-430f290290c8")) IPolicyConfig : IUnknown {
  virtual HRESULT STDMETHODCALLTYPE GetMixFormat() = 0;
  virtual HRESULT STDMETHODCALLTYPE GetDeviceFormat() = 0;
  virtual HRESULT STDMETHODCALLTYPE ResetDeviceFormat() = 0;
  virtual HRESULT STDMETHODCALLTYPE SetDeviceFormat() = 0;
  virtual HRESULT STDMETHODCALLTYPE GetProcessingPeriod() = 0;
  virtual HRESULT STDMETHODCALLTYPE SetProcessingPeriod() = 0;
  virtual HRESULT STDMETHODCALLTYPE GetShareMode() = 0;
  virtual HRESULT STDMETHODCALLTYPE SetShareMode() = 0;
  virtual HRESULT STDMETHODCALLTYPE GetPropertyValue() = 0;
  virtual HRESULT STDMETHODCALLTYPE SetPropertyValue() = 0;
  virtual HRESULT STDMETHODCALLTYPE SetDefaultEndpoint(PCWSTR id, ERole role) = 0;
  virtual HRESULT STDMETHODCALLTYPE SetEndpointVisibility(PCWSTR id, INT visible) = 0;
};
constexpr CLSID kPolicyConfigClient = {0x870af99c, 0x171d, 0x4f9e, {0xaf, 0x0d, 0xe6, 0x3d, 0xf4, 0x0c, 0x2b, 0xc9}};

bool IsVbCable(IMMDevice* d) {
  ComPtr<IPropertyStore> ps;
  PROPVARIANT v;
  PropVariantInit(&v);
  const bool is = SUCCEEDED(d->OpenPropertyStore(STGM_READ, &ps)) &&
      SUCCEEDED(ps->GetValue(PKEY_DeviceInterface_FriendlyName, &v)) && v.vt == VT_LPWSTR &&
      std::wcsstr(v.pwszVal, L"VB-Audio Virtual Cable");
  PropVariantClear(&v);
  return is;
}

DWORD State(IMMDevice* d) {
  DWORD s = 0;
  return SUCCEEDED(d->GetState(&s)) ? s : 0;
}

std::wstring Default(IMMDeviceEnumerator* en, EDataFlow flow, ERole role) {
  ComPtr<IMMDevice> d;
  LPWSTR id = nullptr;
  if (FAILED(en->GetDefaultAudioEndpoint(flow, role, &d)) || FAILED(d->GetId(&id))) return L"";
  std::wstring s = id;
  CoTaskMemFree(id);
  return s;
}

}  // namespace

int SwitchCable(bool on, const std::string& ids, unsigned defaults) {
  CoInitializeEx(nullptr, COINIT_MULTITHREADED);
  ComPtr<IMMDeviceEnumerator> en;
  ComPtr<IPolicyConfig> policy;
  HRESULT hr = CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&en));
  if (SUCCEEDED(hr)) hr = CoCreateInstance(kPolicyConfigClient, nullptr, CLSCTX_ALL, IID_PPV_ARGS(&policy));
  if (FAILED(hr)) { std::printf("cable: not available on this Windows (0x%08lx)\n", hr); return 1; }

  const DWORD from = on ? DEVICE_STATE_DISABLED : DEVICE_STATE_ACTIVE;
  std::vector<std::wstring> names;
  std::vector<ComPtr<IMMDevice>> devices;
  for (size_t at = 0; at < ids.size();) {
    const size_t end = std::min(ids.find(',', at), ids.size());
    const std::wstring id(ids.begin() + long(at), ids.begin() + long(end));   // endpoint ids are ASCII
    at = end + 1;
    ComPtr<IMMDevice> d;
    LPWSTR real = nullptr;
    // Gone since it was enabled (uninstalled): nothing left to disable.
    if (FAILED(en->GetDevice(id.c_str(), &d)) || !State(d.Get())) {
      if (!on) continue;
      std::printf("cable: device not found\n");
      return 1;
    }
    if (!IsVbCable(d.Get())) { std::printf("cable: not VB-Audio Virtual Cable, left alone\n"); return 1; }
    if (FAILED(d->GetId(&real))) return 1;
    names.push_back(real);   // as Windows writes it, to compare with the default devices
    CoTaskMemFree(real);
    devices.push_back(d);
  }

  const EDataFlow flows[] = {eRender, eCapture};
  const ERole roles[] = {eConsole, eMultimedia, eCommunications};
  std::wstring before[2][3];
  for (int f = 0; f < 2; f++) for (int r = 0; r < 3; r++) before[f][r] = Default(en.Get(), flows[f], roles[r]);
  if (!on) std::printf("cable: default %u\n", HeldDefaults(before, names));

  for (size_t i = 0; i < devices.size(); i++) {
    if (State(devices[i].Get()) != from) continue;
    hr = policy->SetEndpointVisibility(names[i].c_str(), on);
    if (FAILED(hr)) std::printf("cable: Windows refused (0x%08lx)\n", hr);
  }
  // The default devices the user had chosen it for, before it was turned off. An endpoint id starts with its flow.
  for (int i = 0; on && i < 6; i++)
    for (const std::wstring& id : names)
      if ((defaults >> i & 1) && before[i / 3][i % 3] != id && !id.compare(0, 7, i < 3 ? L"{0.0.0." : L"{0.0.1.")) {
        hr = policy->SetDefaultEndpoint(id.c_str(), roles[i % 3]);
        std::printf("cable: default %s device again (0x%08lx)\n", i < 3 ? "output" : "input", hr);
      }
  // Windows can make a device that appears the default one, a moment later: the user's sound would go to the cable.
  for (int i = 0; on && i < 20; i++) {
    Sleep(100);
    for (int f = 0; f < 2; f++)
      for (int r = 0; r < 3; r++)
        if (!(defaults >> (f * 3 + r) & 1) && TookDefault(before[f][r], Default(en.Get(), flows[f], roles[r]), names)) {
          hr = policy->SetDefaultEndpoint(before[f][r].c_str(), roles[r]);
          std::printf("cable: default %s device put back (0x%08lx)\n", f ? "input" : "output", hr);
        }
  }
  int wrong = 0;
  for (auto& d : devices) {
    // An unplugged or removed device cannot be active, which is all that disabling is for.
    const DWORD s = State(d.Get());
    if (on ? s != DEVICE_STATE_ACTIVE : s == DEVICE_STATE_ACTIVE) wrong++;
  }
  if (wrong) std::printf("cable: %d of %zu devices not %s\n", wrong, devices.size(), on ? "enabled" : "disabled");
  return wrong ? 1 : 0;
}
