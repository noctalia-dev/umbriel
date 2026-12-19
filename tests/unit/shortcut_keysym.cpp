#include "input/shortcut_keysym.h"

#include "check.h"

#include <cmath>
extern "C" {
#include <wlr/types/wlr_keyboard.h>
}

#include <cstdint>
#include <linux/input-event-codes.h>

using umbriel::matchesShortcutKeysym;
using umbriel::physicalShortcutKeysym;
using umbriel::rawShortcutKeysym;
using umbriel::ShortcutLayouts;
using umbriel::shortcutLayouts;

namespace {

  class Keymap {
  public:
    explicit Keymap(const char* layouts, const char* variant = nullptr)
        : m_context(xkb_context_new(XKB_CONTEXT_NO_FLAGS)) {
      const xkb_rule_names names{
          .rules = nullptr,
          .model = nullptr,
          .layout = layouts,
          .variant = variant,
          .options = nullptr,
      };
      if (m_context != nullptr) {
        m_keymap = xkb_keymap_new_from_names(m_context, &names, XKB_KEYMAP_COMPILE_NO_FLAGS);
      }
    }

    ~Keymap() {
      if (m_keymap != nullptr) {
        xkb_keymap_unref(m_keymap);
      }
      if (m_context != nullptr) {
        xkb_context_unref(m_context);
      }
    }

    Keymap(const Keymap&) = delete;
    Keymap& operator=(const Keymap&) = delete;

    xkb_keymap* get() const { return m_keymap; }

  private:
    xkb_context* m_context = nullptr;
    xkb_keymap* m_keymap = nullptr;
  };

  xkb_keysym_t levelZero(xkb_keymap* keymap, xkb_keycode_t keycode, xkb_layout_index_t layout) {
    const xkb_keysym_t* keysyms = nullptr;
    const int count = xkb_keymap_key_get_syms_by_level(keymap, keycode, layout, 0, &keysyms);
    return count > 0 && keysyms != nullptr ? keysyms[0] : XKB_KEY_NoSymbol;
  }

  constexpr xkb_keycode_t xkbKeycode(uint32_t evdevKeycode) { return evdevKeycode + 8; }

} // namespace

UMBRIEL_TEST(fallsBackToAsciiFromAnotherConfiguredLayout) {
  Keymap keymap("us,de,ru");
  CHECK(keymap.get() != nullptr);
  if (keymap.get() == nullptr) {
    return;
  }

  const xkb_keycode_t keycode = xkbKeycode(KEY_A);
  CHECK_EQ(levelZero(keymap.get(), keycode, 2), xkb_keysym_t{XKB_KEY_Cyrillic_ef});
  CHECK_EQ(rawShortcutKeysym(keymap.get(), keycode, 2), xkb_keysym_t{XKB_KEY_a});
}

UMBRIEL_TEST(keepsAsciiSymbolFromActiveLayout) {
  Keymap keymap("us,de,ru");
  CHECK(keymap.get() != nullptr);
  if (keymap.get() == nullptr) {
    return;
  }

  const xkb_keycode_t keycode = xkbKeycode(KEY_Y);
  CHECK_EQ(levelZero(keymap.get(), keycode, 1), xkb_keysym_t{XKB_KEY_z});
  CHECK_EQ(rawShortcutKeysym(keymap.get(), keycode, 1), xkb_keysym_t{XKB_KEY_z});
}

UMBRIEL_TEST(identifiesAsciiLayoutsAndPhysicalPositions) {
  Keymap keymap("us,ru", ",typewriter");
  CHECK(keymap.get() != nullptr);
  if (keymap.get() == nullptr) {
    return;
  }

  const ShortcutLayouts layouts = shortcutLayouts(keymap.get());
  CHECK(layouts.ascii.size() == 2);
  CHECK(layouts.asciiAt(0));
  CHECK(!layouts.asciiAt(1));
  CHECK(layouts.reference == 0);

  const xkb_keycode_t digitTwo = xkbKeycode(KEY_2);
  CHECK_EQ(levelZero(keymap.get(), digitTwo, 1), xkb_keysym_t{XKB_KEY_minus});
  CHECK_EQ(physicalShortcutKeysym(keymap.get(), digitTwo, layouts.reference), xkb_keysym_t{XKB_KEY_2});

  const xkb_keycode_t minus = xkbKeycode(KEY_MINUS);
  CHECK_EQ(levelZero(keymap.get(), minus, 1), xkb_keysym_t{XKB_KEY_exclam});
  CHECK_EQ(physicalShortcutKeysym(keymap.get(), minus, layouts.reference), xkb_keysym_t{XKB_KEY_minus});

  const xkb_keycode_t letterA = xkbKeycode(KEY_A);
  CHECK_EQ(levelZero(keymap.get(), letterA, 1), xkb_keysym_t{XKB_KEY_Cyrillic_ef});
  CHECK_EQ(physicalShortcutKeysym(keymap.get(), letterA, layouts.reference), xkb_keysym_t{XKB_KEY_a});
  CHECK_EQ(
      physicalShortcutKeysym(keymap.get(), xkbKeycode(KEY_ESC), layouts.reference), xkb_keysym_t{XKB_KEY_NoSymbol}
  );
}

UMBRIEL_TEST(physicalReferenceFindsAnAsciiLayoutAfterNonAscii) {
  Keymap keymap("ru,us", "typewriter,");
  CHECK(keymap.get() != nullptr);
  if (keymap.get() == nullptr) {
    return;
  }

  const ShortcutLayouts layouts = shortcutLayouts(keymap.get());
  CHECK(layouts.ascii.size() == 2);
  CHECK(!layouts.asciiAt(0));
  CHECK(layouts.asciiAt(1));
  CHECK(layouts.reference == 1);
  CHECK_EQ(physicalShortcutKeysym(keymap.get(), xkbKeycode(KEY_2), layouts.reference), xkb_keysym_t{XKB_KEY_2});
  CHECK_EQ(physicalShortcutKeysym(keymap.get(), xkbKeycode(KEY_A), layouts.reference), xkb_keysym_t{XKB_KEY_a});
}

UMBRIEL_TEST(keepsLatinLayoutsAsAscii) {
  Keymap keymap("us,de");
  CHECK(keymap.get() != nullptr);
  if (keymap.get() == nullptr) {
    return;
  }

  const ShortcutLayouts layouts = shortcutLayouts(keymap.get());
  CHECK(layouts.asciiAt(0));
  CHECK(layouts.asciiAt(1));
  CHECK(layouts.reference == 0);
}

UMBRIEL_TEST(doesNotInventAnUnconfiguredLatinLayout) {
  Keymap keymap("ru");
  CHECK(keymap.get() != nullptr);
  if (keymap.get() == nullptr) {
    return;
  }

  const xkb_keycode_t keycode = xkbKeycode(KEY_A);
  CHECK_EQ(levelZero(keymap.get(), keycode, 0), xkb_keysym_t{XKB_KEY_Cyrillic_ef});
  CHECK_EQ(rawShortcutKeysym(keymap.get(), keycode, 0), xkb_keysym_t{XKB_KEY_Cyrillic_ef});

  const ShortcutLayouts layouts = shortcutLayouts(keymap.get());
  CHECK(layouts.ascii.size() == 1);
  CHECK(!layouts.asciiAt(0));
  CHECK(layouts.reference == XKB_LAYOUT_INVALID);
  CHECK_EQ(physicalShortcutKeysym(keymap.get(), keycode, layouts.reference), xkb_keysym_t{XKB_KEY_NoSymbol});
}

UMBRIEL_TEST(chordMatchingIgnoresOnlyCapsAndNumLock) {
  CHECK(matchesShortcutKeysym(
      WLR_MODIFIER_CTRL, XKB_KEY_m, WLR_MODIFIER_CTRL | WLR_MODIFIER_CAPS | WLR_MODIFIER_MOD2, XKB_KEY_M,
      XKB_KEY_NoSymbol
  ));
  CHECK(!matchesShortcutKeysym(WLR_MODIFIER_CTRL, XKB_KEY_m, 0, XKB_KEY_m, XKB_KEY_m));
  CHECK(
      !matchesShortcutKeysym(WLR_MODIFIER_CTRL, XKB_KEY_m, WLR_MODIFIER_CTRL | WLR_MODIFIER_SHIFT, XKB_KEY_M, XKB_KEY_m)
  );
  CHECK(
      !matchesShortcutKeysym(WLR_MODIFIER_CTRL, XKB_KEY_m, WLR_MODIFIER_CTRL | WLR_MODIFIER_MOD3, XKB_KEY_m, XKB_KEY_m)
  );
}

UMBRIEL_TEST(chordMatchingUsesBothEffectiveAndRawSymbols) {
  CHECK(matchesShortcutKeysym(WLR_MODIFIER_LOGO, XKB_KEY_a, WLR_MODIFIER_LOGO, XKB_KEY_Cyrillic_ef, XKB_KEY_a));
  CHECK(
      matchesShortcutKeysym(WLR_MODIFIER_LOGO, XKB_KEY_Cyrillic_ef, WLR_MODIFIER_LOGO, XKB_KEY_Cyrillic_EF, XKB_KEY_a)
  );
  CHECK(!matchesShortcutKeysym(WLR_MODIFIER_LOGO, XKB_KEY_a, WLR_MODIFIER_LOGO, XKB_KEY_Cyrillic_ef, XKB_KEY_b));
}

int main() { return RUN_TESTS(); }
