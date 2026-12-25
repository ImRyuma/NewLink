// Checks desktop mode's keyboard: the headset's layouts (headset/src/keyboard.h) and the input events the PC makes of
// its keys (desktop/keys.h). Injects nothing, unless given --inject: then it types into a text box of its own, and
// stops when that window is not the focused one.
// --draw prints the keys' boxes (layout, state, row, x, w, key) to look at a layout without a headset.
// Build: stream/build.ps1 -Targets keyboard_test.
#include <cstdio>
#include <cstring>
#include <set>
#include <string>

#include "../desktop/keys.h"
#include "../headset/src/keyboard.h"

static int failures = 0;
static void Check(bool ok, const char* what) {
  if (!ok) failures++;
  std::printf("%s %s\n", ok ? "ok    " : "FAILED", what);
}

static constexpr uint32_t kShift = Keyboard::kModifier | nlp::kKeyShift, kCtrl = Keyboard::kModifier | nlp::kKeyCtrl,
                          kAlt = Keyboard::kModifier | nlp::kKeyAlt, kWin = Keyboard::kModifier | nlp::kKeyWin;

static bool Has(const Keyboard& k, bool azerty, uint32_t key) {
  for (auto& c : k.Caps(azerty)) if (c.key == key) return true;
  return false;
}

// Presses keys as the panel does: each must be shown when its turn comes. The last one's KeyPress, 0 when none.
static nlp::KeyPress Type(Keyboard& k, bool azerty, std::initializer_list<uint32_t> keys) {
  nlp::KeyPress out{};
  for (uint32_t key : keys) {
    out = {};
    if (!Has(k, azerty, key)) { std::printf("       key %x is not shown\n", key); return {}; }
    k.Press(key, &out);
  }
  return out;
}

static bool Is(const nlp::KeyPress& p, uint32_t key, uint32_t modifiers) { return p.key == key && p.modifiers == modifiers; }

static void Layouts() {
  for (bool azerty : {false, true}) {
    std::set<uint32_t> reachable;
    bool fits = true;
    for (int state = 0; state < 8; state++) {
      Keyboard k;
      nlp::KeyPress p;
      if (state & 1) k.Press(kShift, &p);
      if (state & 2) k.Press(Keyboard::kCapsLock, &p);
      if (state & 4) k.Press(Keyboard::kAccents, &p);
      float x = 0;
      int row = 0;
      for (auto& c : k.Caps(azerty)) {
        if (c.row != row) { fits &= std::abs(x - Keyboard::kUnits) < 0.01f; row++; x = 0; }
        fits &= c.row == row && std::abs(c.x - x) < 0.01f && c.w > 0.99f;
        x = c.x + c.w;
        reachable.insert(c.key);
      }
      fits &= row == Keyboard::kRows - 1 && std::abs(x - Keyboard::kUnits) < 0.01f;
    }
    Check(fits, azerty ? "azerty: rows full, no key over another" : "qwerty: rows full, no key over another");
    bool all = true;
    for (uint32_t c = ' '; c < 0x7F; c++) all &= reachable.count(c) == 1;
    for (const char16_t* c = u"àâäæçéèêëîïôöœùûüÿÀÂÄÆÇÉÈÊËÎÏÔÖŒÙÛÜŸ«»€’°"; *c; c++) all &= reachable.count(*c) == 1;
    for (uint32_t c : {nlp::kKeyBackspace, nlp::kKeyTab, nlp::kKeyEnter, nlp::kKeyEscape, nlp::kKeyLeft, nlp::kKeyUp,
                       nlp::kKeyRight, nlp::kKeyDown}) all &= reachable.count(c) == 1;
    Check(all, azerty ? "azerty: ASCII, French characters and commands" : "qwerty: ASCII, French characters and commands");
  }
  Keyboard k;
  Check(Is(Type(k, false, {kShift, 'A'}), 'A', nlp::kKeyShift) && Is(Type(k, false, {'a'}), 'a', 0), "Shift is for one key");
  Check(Is(Type(k, true, {Keyboard::kCapsLock, 'A'}), 'A', 0) && Is(Type(k, true, {'B'}), 'B', 0) && Has(k, true, 0xE9),
        "Caps Lock stays, letters only");
  k = {};
  Check(Is(Type(k, true, {kCtrl, 'c'}), 'c', nlp::kKeyCtrl) && Is(Type(k, true, {'c'}), 'c', 0), "Ctrl+C, then c");
  Check(Is(Type(k, true, {kCtrl, kShift, '1'}), '1', nlp::kKeyCtrl), "Ctrl+1 on AZERTY");
  Check(Is(Type(k, false, {kAlt, nlp::kKeyTab}), nlp::kKeyTab, nlp::kKeyAlt), "Alt+Tab");
  Check(Is(Type(k, false, {kWin, kWin}), nlp::kKeyStart, 0) && Is(Type(k, false, {'a'}), 'a', 0), "Win twice: Win alone");
  Check(Is(Type(k, false, {kCtrl, kCtrl, 'a'}), 'a', 0), "Ctrl twice: nothing held");
  Check(Is(Type(k, false, {Keyboard::kAccents, kShift, 0xCA}), 0xCA, 0) && Has(k, false, 'q'), "accents: for one key");
}

static bool Same(const std::vector<INPUT>& in, std::initializer_list<int> want) {   // virtual keys, negative: released
  if (in.size() != want.size()) return false;
  size_t i = 0;
  for (int w : want) {
    const KEYBDINPUT& k = in[i++].ki;
    if (k.wVk != std::abs(w) || (k.dwFlags & KEYEVENTF_UNICODE) || ((k.dwFlags & KEYEVENTF_KEYUP) != 0) != (w < 0)) return false;
  }
  return true;
}

static void Conversion() {
  using newlink::KeyInputs;
  const HKL l = GetKeyboardLayout(0);
  auto in = KeyInputs({0xE9, 0}, l);
  Check(in.size() == 2 && in[0].ki.wVk == 0 && in[0].ki.wScan == 0xE9 && in[0].ki.dwFlags == KEYEVENTF_UNICODE &&
        in[1].ki.dwFlags == (KEYEVENTF_UNICODE | KEYEVENTF_KEYUP), "a character is typed as such");
  Check(Same(KeyInputs({'c', nlp::kKeyCtrl}, l), {VK_CONTROL, 'C', -'C', -VK_CONTROL}), "Ctrl+C");
  Check(Same(KeyInputs({nlp::kKeyTab, nlp::kKeyAlt}, l), {VK_MENU, VK_TAB, -VK_TAB, -VK_MENU}), "Alt+Tab");
  Check(Same(KeyInputs({'T', nlp::kKeyCtrl | nlp::kKeyShift}, l),
             {VK_CONTROL, VK_SHIFT, 'T', -'T', -VK_SHIFT, -VK_CONTROL}), "Ctrl+Shift+T, released in reverse");
  Check(Same(KeyInputs({nlp::kKeyStart, 0}, l), {VK_LWIN, -VK_LWIN}), "Win alone");
  in = KeyInputs({nlp::kKeyLeft, nlp::kKeyShift}, l);
  Check(Same(in, {VK_SHIFT, VK_LEFT, -VK_LEFT, -VK_SHIFT}) && (in[1].ki.dwFlags & KEYEVENTF_EXTENDEDKEY), "Shift+Left");
  bool none = true;
  for (uint32_t key : {0u, 7u, 0x7Fu, 0x9Fu, 0xD800u, 0xDFFFu, 0x10005u, 0x20001u, 0xFFFFFFFFu})
    for (uint32_t m : {0u, 2u}) none &= KeyInputs({key, m}, l).empty();
  none &= KeyInputs({'a', 16}, l).empty() && KeyInputs({'a', 0xFFFFFFFF}, l).empty();
  Check(none, "anything else is refused");
}

static std::wstring TextOf(HWND edit) {
  MSG m;
  for (int i = 0; i < 15; i++) {
    while (PeekMessageW(&m, nullptr, 0, 0, PM_REMOVE)) { TranslateMessage(&m); DispatchMessageW(&m); }
    Sleep(10);
  }
  wchar_t b[256] = L"";
  GetWindowTextW(edit, b, 256);
  return b;
}

static void Inject() {
  HWND edit = CreateWindowExW(WS_EX_TOPMOST, L"EDIT", L"", WS_OVERLAPPEDWINDOW | WS_VISIBLE, 100, 100, 500, 120, nullptr,
                              nullptr, nullptr, nullptr);
  SetForegroundWindow(edit);
  SetFocus(edit);
  TextOf(edit);
  auto type = [&](std::initializer_list<nlp::KeyPress> keys) {
    for (auto& k : keys) {
      auto in = newlink::KeyInputs(k, GetKeyboardLayout(0));
      if (GetForegroundWindow() != edit) { std::printf("       the text box is not focused: nothing typed\n"); return std::wstring(); }
      SendInput(UINT(in.size()), in.data(), sizeof(INPUT));
      TextOf(edit);
    }
    return TextOf(edit);
  };
  Check(type({{'a', 0}, {0xE9, 0}, {0x152, 0}, {0x20AC, 0}, {'@', 0}, {'Z', nlp::kKeyShift}, {' ', 0}, {'1', 0}}) ==
        L"a\u00E9\u0152\u20AC@Z 1", "injected: characters");
  Check(type({{nlp::kKeyBackspace, 0}, {nlp::kKeyLeft, 0}, {nlp::kKeyLeft, 0}, {'x', 0}}) == L"a\u00E9\u0152\u20AC@xZ ",
        "injected: Backspace and arrows");
  Check(type({{'a', nlp::kKeyCtrl}, {'b', 0}}) == L"b", "injected: Ctrl+A selects all, then typed over");
  Check(type({{nlp::kKeyLeft, nlp::kKeyShift}, {'c', 0}}) == L"c", "injected: Shift+Left selects");
  bool held = false;
  for (int vk : {VK_CONTROL, VK_SHIFT, VK_MENU, VK_LWIN}) held |= (GetAsyncKeyState(vk) & 0x8000) != 0;
  Check(!held, "injected: no modifier left held");
  DestroyWindow(edit);
}

static void Draw() {
  for (int azerty = 0; azerty < 2; azerty++)
    for (int state = 0; state < 3; state++) {   // plain, Shift, accents
      Keyboard k;
      nlp::KeyPress p;
      if (state) k.Press(state == 1 ? kShift : uint32_t(Keyboard::kAccents), &p);
      for (auto& c : k.Caps(azerty != 0)) std::printf("%d %d %d %.3f %.3f %u %d\n", azerty, state, c.row, c.x, c.w, c.key, c.lit);
    }
}

int main(int argc, char** argv) {
  if (argc > 1 && !std::strcmp(argv[1], "--draw")) { Draw(); return 0; }
  Layouts();
  Conversion();
  if (argc > 1 && !std::strcmp(argv[1], "--inject")) Inject();
  std::printf("%d failed\n", failures);
  return failures ? 1 : 0;
}
