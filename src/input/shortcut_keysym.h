#pragma once

#include <cstdint>
#include <vector>
#include <xkbcommon/xkbcommon.h>

namespace umbriel {

  // Which configured layouts have ASCII letters, and which of them supplies
  // physical key positions for binds in non-Latin layouts.
  struct ShortcutLayouts {
    std::vector<uint8_t> ascii;
    xkb_layout_index_t reference = XKB_LAYOUT_INVALID;

    bool asciiAt(xkb_layout_index_t layout) const { return layout < ascii.size() && ascii[layout] != 0; }
  };

  // Return the active layout's level-zero symbol. When it is printable
  // non-ASCII, prefer the first printable ASCII symbol for the same key in
  // another configured layout.
  xkb_keysym_t rawShortcutKeysym(xkb_keymap* keymap, xkb_keycode_t keycode, xkb_layout_index_t effectiveLayout);

  ShortcutLayouts shortcutLayouts(xkb_keymap* keymap);

  // Return the printable ASCII level-zero symbol for a key in the reference
  // layout, so binds follow physical key positions in non-Latin layouts.
  // XKB_KEY_NoSymbol when no such layout or key applies.
  xkb_keysym_t physicalShortcutKeysym(xkb_keymap* keymap, xkb_keycode_t keycode, xkb_layout_index_t referenceLayout);

  // Lock masks do not participate in chord matching. The raw symbol provides
  // the configured-layout fallback alongside the effective, lowercased symbol.
  bool matchesShortcutKeysym(
      uint32_t expectedModifiers, xkb_keysym_t expectedKeysym, uint32_t modifiers, xkb_keysym_t keysym,
      xkb_keysym_t rawKeysym
  );

} // namespace umbriel
