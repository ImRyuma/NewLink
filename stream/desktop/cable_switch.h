// newlink_desktop --cable-on / --cable-off: enables or disables VB-Audio Virtual Cable in Windows (cable_switch.cpp).
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <string>
#include <vector>

// Windows made a device just enabled (`ids`) its default: `before` must be put back. Nothing to put back when there was
// no default device, or when it already was one of them.
inline bool TookDefault(const std::wstring& before, const std::wstring& now, const std::vector<std::wstring>& ids) {
  auto ours = [&](const std::wstring& d) {
    for (const std::wstring& id : ids) if (id == d) return true;
    return false;
  };
  return !before.empty() && !ours(before) && ours(now);
}

// ids: endpoint ids separated by commas. 0 when every device is in the state wanted; prints why otherwise.
int SwitchCable(bool on, const std::string& ids);
