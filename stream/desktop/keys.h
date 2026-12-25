// Desktop mode's keyboard: turns a key of the headset (nlp::KeyPress) into the input events to inject. Apart from
// desktop.cpp so that tools/keyboard_test.cpp checks it.
#pragma once
#include <windows.h>

#include <vector>

#include "../src/nl_protocol.h"

namespace newlink {

// The key goes down and up, with its modifiers around it, in one SendInput: nothing stays held whatever happens to the
// headset. A character is typed as such, whatever the PC's layout; with Ctrl, Alt or Win it is a shortcut, which
// programs know by its virtual key, in `layout` (the focused window's). Empty: not a key this protocol allows, or a
// shortcut on a character that layout does not have.
inline std::vector<INPUT> KeyInputs(const nlp::KeyPress& k, HKL layout) {
  std::vector<INPUT> in;
  if (k.modifiers & ~uint32_t(nlp::kKeyShift | nlp::kKeyCtrl | nlp::kKeyAlt | nlp::kKeyWin)) return in;
  uint32_t modifiers = k.modifiers;
  WORD vk = 0;
  switch (k.key) {
    case nlp::kKeyBackspace: vk = VK_BACK; break;
    case nlp::kKeyTab: vk = VK_TAB; break;
    case nlp::kKeyEnter: vk = VK_RETURN; break;
    case nlp::kKeyEscape: vk = VK_ESCAPE; break;
    case ' ': vk = VK_SPACE; break;
    case nlp::kKeyLeft: vk = VK_LEFT; break;
    case nlp::kKeyUp: vk = VK_UP; break;
    case nlp::kKeyRight: vk = VK_RIGHT; break;
    case nlp::kKeyDown: vk = VK_DOWN; break;
    case nlp::kKeyStart: vk = VK_LWIN; break;
    default:
      // Characters of one UTF-16 unit, no control characters.
      if (k.key < ' ' || (k.key >= 0x7F && k.key < 0xA0) || (k.key >= 0xD800 && k.key < 0xE000) || k.key > 0xFFFF) return in;
      if (!(modifiers & ~uint32_t(nlp::kKeyShift))) {
        for (DWORD up : {DWORD(0), DWORD(KEYEVENTF_KEYUP)}) {
          INPUT i{};
          i.type = INPUT_KEYBOARD;
          i.ki.wScan = WORD(k.key);
          i.ki.dwFlags = KEYEVENTF_UNICODE | up;
          in.push_back(i);
        }
        return in;
      }
      if (k.key >= 'a' && k.key <= 'z') vk = WORD(k.key - 32);
      else if ((k.key >= 'A' && k.key <= 'Z') || (k.key >= '0' && k.key <= '9')) vk = WORD(k.key);
      else {
        const SHORT s = VkKeyScanExW(WCHAR(k.key), layout);
        if (s == -1 || (HIBYTE(s) & ~1)) return in;   // not on that layout, or with AltGr: another shortcut
        vk = LOBYTE(s);
        if (HIBYTE(s) & 1) modifiers |= nlp::kKeyShift;
      }
  }
  auto add = [&](WORD key, DWORD up) {
    INPUT i{};
    i.type = INPUT_KEYBOARD;
    i.ki.wVk = key;
    i.ki.wScan = WORD(MapVirtualKeyExW(key, MAPVK_VK_TO_VSC, layout));
    const bool extended = key == VK_LWIN || (key >= VK_LEFT && key <= VK_DOWN);
    i.ki.dwFlags = up | (extended ? KEYEVENTF_EXTENDEDKEY : 0);
    in.push_back(i);
  };
  const struct { uint32_t bit; WORD vk; } held[] = {
      {nlp::kKeyCtrl, VK_CONTROL}, {nlp::kKeyAlt, VK_MENU}, {nlp::kKeyShift, VK_SHIFT}, {nlp::kKeyWin, VK_LWIN}};
  for (auto& m : held) if (modifiers & m.bit) add(m.vk, 0);
  add(vk, 0);
  add(vk, KEYEVENTF_KEYUP);
  for (int m = 3; m >= 0; m--) if (modifiers & held[m].bit) add(held[m].vk, KEYEVENTF_KEYUP);
  return in;
}

}  // namespace newlink
