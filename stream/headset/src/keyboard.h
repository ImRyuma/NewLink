// Desktop mode's on-screen keyboard: its layouts and what pressing a key does. Drawn and pointed at by panel.cpp; no
// Android here, so that tools/keyboard_test.cpp checks it on the PC.
#pragma once
#include <cstdint>
#include <vector>

#include "../../src/nl_protocol.h"

class Keyboard {
 public:
  static constexpr int kRows = 5;
  static constexpr float kUnits = 15.8f;   // a row's width, in letter keys
  // Keys that stay on the headset, above what nlp::KeyPress carries: a modifier (with its nlp::KeyModifier bit), Caps
  // Lock and the page of accents and symbols.
  enum Own : uint32_t { kModifier = 0x20000, kCapsLock = 0x40000, kAccents = 0x80000 };

  struct Cap {
    float x, w;     // units
    int row;
    uint32_t key;   // the character it shows now, an nlp::KeyCommand or one of Own
    bool lit;       // a modifier waiting for the next key, Caps Lock on, the accents shown
  };

  std::vector<Cap> Caps(bool azerty) const {
    // The four rows of characters, then the same with Shift (null: the capital letters).
    static const char16_t* const kQwerty[2][4] = {
        {u"`1234567890-=", u"qwertyuiop[]\\", u"asdfghjkl;'", u"zxcvbnm,./"},
        {u"~!@#$%^&*()_+", u"QWERTYUIOP{}|", u"ASDFGHJKL:\"", u"ZXCVBNM<>?"}};
    static const char16_t* const kAzerty[2][4] = {
        {u"²&é\"'(-è_çà)=", u"azertyuiop^$@", u"qsdfghjklmù*", u"<wxcvbn,;:!"},
        {u"#1234567890°+", u"AZERTYUIOP¨£€", u"QSDFGHJKLM%µ", u">WXCVBN?./§"}};
    static const char16_t* const kAccented[2][4] = {
        {u"~#{[|`\\^@]}€°", u"éèêëàâäùûü«»…", u"îïôöçœæÿñ¿¡", u"’“”–—•·×÷£"}, {}};
    const auto& rows = accents_ ? kAccented : azerty ? kAzerty : kQwerty;
    std::vector<Cap> out;
    float x = 0;
    int r = 0;
    auto add = [&](uint32_t key, float w, bool lit = false) { out.push_back({x, w, r, key, lit}); x += w; };
    auto chars = [&] {
      for (int i = 0; rows[0][r][i]; i++) add(Shown(rows[0][r][i], rows[1][r] ? rows[1][r][i] : 0), 1);
    };
    auto end = [&] { out.back().w = kUnits - out.back().x; x = 0; r++; };   // the row's last key takes what is left
    auto modifier = [&](uint32_t bit, float w) { add(kModifier | bit, w, (modifiers_ & bit) != 0); };
    add(nlp::kKeyEscape, 1.4f); chars(); add(nlp::kKeyBackspace, 1); end();
    add(nlp::kKeyTab, 1.6f); chars(); end();
    add(kCapsLock, 1.9f, caps_); chars(); add(nlp::kKeyEnter, 1); end();
    int n = 0;
    while (rows[0][3][n]) n++;
    modifier(nlp::kKeyShift, 12.6f - float(n)); chars(); add(nlp::kKeyUp, 1); modifier(nlp::kKeyShift, 1); end();
    modifier(nlp::kKeyCtrl, 1.4f); modifier(nlp::kKeyWin, 1.4f); modifier(nlp::kKeyAlt, 1.4f);
    add(kAccents, 1.6f, accents_); add(' ', 5.8f);
    add(nlp::kKeyLeft, 1); add(nlp::kKeyDown, 1); add(nlp::kKeyRight, 1); end();
    return out;
  }

  // A press on a Cap. True: `out` goes to the PC. Modifiers and accents are for one key; Win twice is Win alone.
  bool Press(uint32_t key, nlp::KeyPress* out) {
    if (key == kCapsLock) { caps_ = !caps_; return false; }
    if (key == kAccents) { accents_ = !accents_; return false; }
    if (key == (kModifier | nlp::kKeyWin) && (modifiers_ & nlp::kKeyWin)) {
      modifiers_ &= ~uint32_t(nlp::kKeyWin);
      key = nlp::kKeyStart;
    } else if (key & kModifier) {
      modifiers_ ^= key & 0xF;
      return false;
    }
    *out = {key, modifiers_};
    // Shift already chose this character: Ctrl+1 on AZERTY, where digits need Shift, is not Ctrl+Shift+1.
    const bool letter = (key >= 'a' && key <= 'z') || (key >= 'A' && key <= 'Z');
    if (key > ' ' && key < nlp::kKeyLeft && !letter) out->modifiers &= ~uint32_t(nlp::kKeyShift);
    modifiers_ = 0;
    accents_ = false;
    return true;
  }

 private:
  static char16_t Upper(char16_t c) {
    if ((c >= u'a' && c <= u'z') || (c >= 0xE0 && c <= 0xFE && c != 0xF7)) return char16_t(c - 32);
    return c == 0xFF ? char16_t(0x178) : c == 0x153 ? char16_t(0x152) : c;   // Ÿ, Œ
  }
  uint32_t Shown(char16_t c, char16_t shifted) const {
    const char16_t up = Upper(c);
    if (!shifted) shifted = up;
    const bool shift = (modifiers_ & nlp::kKeyShift) != 0;
    return (up != c && shifted == up ? shift != caps_ : shift) ? shifted : c;   // Caps Lock: letters only
  }

  uint32_t modifiers_ = 0;   // nlp::KeyModifier
  bool caps_ = false, accents_ = false;
};
