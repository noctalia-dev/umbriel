#!/usr/bin/env bash
# Pointer events that leave the cursor stationary must not replace a keyboard-selected spread card. Closing the spread
# other than by cancelling activates the highlighted card; Escape cancels it.
set -euo pipefail
source "$UMBRIEL_HARNESS_LIB"

readonly LEFT_LOG="$UMBRIEL_RUNTIME_DIR/spread-left.log"
readonly RIGHT_LOG="$UMBRIEL_RUNTIME_DIR/spread-right.log"

cat >> "$UMBRIEL_CONFIG" <<'EOF'

[input.focus]
follows_mouse = "off"

[input.cursor]
follows_focus = false

[appearance]
border_width = 0

[animation.dim_unfocused]
dim = 0.25

[animation.overview]
duration_ms = 100

[layout.scrolling]
default_extent_fraction = 0.5
EOF
"$UMBRIEL" msg config-reload > /dev/null

pointer() {
  "$UMBRIEL_POINTER_CLIENT" 1280 720 "$@"
}

expect_focus() {
  if ! "$UMBRIEL" windows --json | jq -e --arg title "$1" 'any(.[]; .title == $title and .focused and .active)' > /dev/null; then
    echo "$2: expected focus on $1: $("$UMBRIEL" windows --json)"
    exit 1
  fi
}

assert_spread_shade() {
  local bright=$1 other=$2 region live inactive
  local shade=${3:-"${other} > 0.65 && ${other} < 0.95"}
  local image="$UMBRIEL_RUNTIME_DIR/spread-shade.png"
  grim "$image"
  # The workspace strip occupies the left edge and the full-size cards occupy the grid to its right.
  for region in 176x720+0+0 1088x720+192+0; do
    live=$("$UMBRIEL_PIXEL_PROBE" "$image" count "${bright} > 0.97 && g < 0.02 && ${other} < 0.02" "$region")
    inactive=$("$UMBRIEL_PIXEL_PROBE" "$image" count "${shade} && g < 0.02 && ${bright} < 0.02" "$region")
    if ((live < 100 || inactive < 100)); then
      echo "Spread shade did not follow selection in $region: bright=$live inactive=$inactive"
      return 1
    fi
  done
}

FILL_COLOR=0xFFFF0000 "$UMBRIEL_UNMAP_CLIENT" spread-left 1200 700 > "$LEFT_LOG" 2>&1 &
await_window spread-left
FILL_COLOR=0xFF0000FF "$UMBRIEL_UNMAP_CLIENT" spread-right 1200 700 > "$RIGHT_LOG" 2>&1 &
await_window spread-right
left_id=$(window_by_title spread-left | jq -r .id)
"$UMBRIEL" msg window-focus "$left_id" > /dev/null
"$UMBRIEL" settle

"$UMBRIEL" msg overview-open spread > /dev/null
"$UMBRIEL" settle
# Two side-by-side cards: keep the pointer over the left card while the arrow selects the right one.
pointer move 350 360
"$UMBRIEL" settle
assert_spread_shade r b
pointer keyboard-only tap 106 # Right
pointer relative 0 0
"$UMBRIEL" settle
assert_spread_shade b r
pointer keyboard-only tap 28 # Enter
"$UMBRIEL" settle
expect_focus spread-right "stationary pointer event replaced keyboard selection"
grim "$UMBRIEL_RUNTIME_DIR/desktop-shade.png"
desktop_dim=$("$UMBRIEL_PIXEL_PROBE" "$UMBRIEL_RUNTIME_DIR/desktop-shade.png" count 'r > 0.65 && r < 0.95 && g < 0.02 && b < 0.02')
if ((desktop_dim < 1000)); then
  echo "closing Spread did not restore desktop dimming: dim=$desktop_dim"
  exit 1
fi
pointer keyboard-only tap 30 # A
await_events "$RIGHT_LOG" 'key 30 1' 1

# A real pointer movement must still select the card under it, even though desktop hover focus is off.
"$UMBRIEL" msg overview-open spread > /dev/null
"$UMBRIEL" settle
pointer relative 1 0
pointer keyboard-only tap 28
"$UMBRIEL" settle
expect_focus spread-left "real pointer motion did not select the hovered card"

# The same unfocused blue card now opts out of dimming in both the grid and the workspace strip.
cat >> "$UMBRIEL_CONFIG" <<'EOF'

[[window_rule]]
match.title = "^spread-right$"
animation.dim_unfocused.dim = 0.0
EOF
"$UMBRIEL" msg config-reload > /dev/null
"$UMBRIEL" msg overview-open spread > /dev/null
"$UMBRIEL" settle
assert_spread_shade r b 'b > 0.97'

# The toggle that dismisses the spread activates the highlighted card, as Enter would.
pointer keyboard-only tap 106 # Right
"$UMBRIEL" msg overview-toggle spread > /dev/null
"$UMBRIEL" settle
expect_focus spread-right "overview-toggle did not activate the selected window"

# Escape cancels: the window focused before the spread keeps focus.
"$UMBRIEL" msg overview-open spread > /dev/null
"$UMBRIEL" settle
pointer keyboard-only tap 105 # Left
pointer keyboard-only tap 1 # Escape
"$UMBRIEL" settle
expect_focus spread-right "Escape activated the selected window instead of cancelling"

# A focus moved over IPC while the spread is up does not replace its highlight: closing activates the highlighted card.
"$UMBRIEL" msg overview-open spread > /dev/null
"$UMBRIEL" settle
"$UMBRIEL" msg window-focus "$left_id" > /dev/null
"$UMBRIEL" msg overview-close > /dev/null
"$UMBRIEL" settle
expect_focus spread-right "overview-close restored the IPC focus instead of the highlighted card"

echo "spread keyboard selection survives stationary pointer events, real motion still selects a card, closing activates the highlighted card, and Escape cancels it"
