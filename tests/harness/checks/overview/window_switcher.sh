#!/usr/bin/env bash
# Selection is provisional until Alt is released. Neither the initiating Tab nor a cancellation belongs to a client.
set -euo pipefail
source "$UMBRIEL_HARNESS_LIB"

cat >> "$UMBRIEL_CONFIG" <<'EOF'

[animation]
enabled = false

[overview.switcher]
mru = true
show_count = true

[keybinds]
"Alt+Tab" = "window-switcher-hold"
"Print" = "screenshot-region"
"F1" = "screenshot-region"
"Alt+F1" = "window-switcher-close"
"F2" = "window-switcher-close"
"F3" = "screenshot-region"
"Alt+F3" = { release = "window-switcher-close" }
EOF
"$UMBRIEL" msg config-reload >/dev/null

keys() { "$UMBRIEL_POINTER_CLIENT" 1280 720 keyboard-only "$@"; }
expect_focus() {
  "$UMBRIEL" settle >/dev/null
  if ! window_by_title "$1" | jq -e '.focused' >/dev/null; then
    echo "expected $1 to have focus: $("$UMBRIEL" windows --json)"
    exit 1
  fi
}

for name in one two three; do
  "$UMBRIEL_UNMAP_CLIENT" "$name" 600 400 >"$UMBRIEL_RUNTIME_DIR/$name.log" 2>&1 &
  await_window "$name"
  expect_focus "$name"
done

# A quick chord must work even when no frame is presented between the press and release.
keys mod alt tap 15 mod none
expect_focus two
keys mod alt tap 15 mod none
expect_focus three
keys mod alt tap 15 tap 1 mod none
expect_focus three
pointer_hold 1280 720 keyboard-only mod alt tap 15 tap 15 -- mod none
expect_focus three
pointer_release
expect_focus one

# Escape cancels the selector, leaving Enter for the switcher.
"$UMBRIEL" msg window-switcher-cycle current reverse >/dev/null
"$UMBRIEL" msg screenshot-region --pipe "cat > /dev/null" >/dev/null
keys tap 1 tap 28
expect_focus two
"$UMBRIEL" msg window-switcher-open >/dev/null
"$UMBRIEL" msg window-switcher-close >/dev/null
expect_focus two

# Holding Alt permits the Print screenshot, but leaves plain F2 alone and respects an explicit Alt+F1.
keys mod alt tap 15 tap 60 tap 99 tap 1 mod none
expect_focus one
keys mod alt tap 15 tap 59 mod none
expect_focus one

# A release-only binding reserves the press too. The selector must still be free until F3 is released.
pointer_hold 1280 720 keyboard-only mod alt tap 15 key-press 61 -- tap 1 key-release 61 mod none
"$UMBRIEL" msg screenshot-region --pipe "cat > /dev/null" >/dev/null
pointer_release
expect_focus one

expect_selection_blocked() {
  if "$UMBRIEL" msg screenshot-region --pipe "cat > /dev/null" >/dev/null 2>&1; then
    echo "selection took over $1"
    exit 1
  fi
}

# Neither a right click nor a press on the count label activates a tile. Both still own their releases.
"$UMBRIEL" msg window-switcher-cycle >/dev/null
"$UMBRIEL" settle >/dev/null
pointer_hold 1280 720 move 640 360 press 273 -- move 640 168 press 272 release 273 mark label hold release 272 mark released hold
expect_selection_blocked "a right click on a tile"
pointer_step label
expect_selection_blocked "a held press on the switcher background"
"$UMBRIEL" msg window-switcher-close >/dev/null
expect_selection_blocked "a press held past switcher dismissal"
pointer_step released
"$UMBRIEL" msg screenshot-region --pipe "cat > /dev/null" >/dev/null
keys tap 1
pointer_release

"$UMBRIEL" msg window-switcher-cycle >/dev/null
"$UMBRIEL" settle >/dev/null
pointer_hold 1280 720 move 640 360 press 272 -- release 272
expect_selection_blocked "a held switcher tile"
pointer_release
expect_focus two
if grep -E '^key (1|15|28|59|60|61|99) 1$' "$UMBRIEL_RUNTIME_DIR"/{one,two,three}.log; then
  echo 'switcher input reached an application'
  exit 1
fi
