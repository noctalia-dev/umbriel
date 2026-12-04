#!/usr/bin/env bash
# harness: outputs=1
# An overview card paints the mean its window resolved in "average" mode rather than reading it again per card,
# and falls back to the palette in "fixed" mode.
set -euo pipefail
source "$(dirname "$UMBRIEL_HARNESS_LIB")/title_bar.sh"

readonly CLIENT="${UMBRIEL_UNMAP_CLIENT:-./build-debug/tests/unmap-client}"
readonly LOG="$UMBRIEL_RUNTIME_DIR/card-title-bar.log"
readonly FRAME="$UMBRIEL_RUNTIME_DIR/card-title-bar.png"

# $1 color_source, $2 extra [appearance.title_bar] lines, $3 background, $4 text
configure() {
  title_bar_adaptive_config "$1" '' "$3" "$4" \
    "color_source_height = 1
button_background = false
button_glyph = \"never\"
title_shadow = false
${2:-}" \
    '' 0 'enabled = false' \
    '[colors]
backdrop = "#000000FF"

[colors.overview]
background_tint = "#000000FF"
workspace_background = "#000000FF"

[overview]
zoom = 0.5'
}

# The card is the window scaled by the overview zoom and placed above its workspace row: a 480x300 window at zoom 0.5
# puts its 28 px bar here, so counting this row alone separates the card from the live window below it.
readonly BAR="236x14+522+185"

# The mean of a light top edge, which the magenta palette cannot reach; the palette itself, which must not paint the bar
# while the mean is known.
readonly mean='r > 0.85 && r < 0.98 && g > 0.85 && g < 0.98 && b > 0.85 && b < 0.98'
readonly palette='r > 0.8 && g < 0.15 && b > 0.8'

[[ -x $CLIENT ]] || fail "unmap client is not built"

# A reload can close the overview, so each card is captured from a close/open pair rather than assumed to be on screen.
shoot_card() {
  "$UMBRIEL" msg overview-close > /dev/null
  "$UMBRIEL" settle
  "$UMBRIEL" msg overview-open > /dev/null
  shot
}

configure average 'title_contrast = false' '#FF00FFFF' '#202020FF'
FILL_COLOR=0xFF202020 TOP_BAND_COLOR=0xFFF0F0F0 TOP_BAND_HEIGHT=1 \
  "$CLIENT" card-title-bar 480 300 < /dev/null > "$LOG" 2>&1 &
await_window card-title-bar || fail "the card client never mapped"

# The card carries the mean its window read; a card that dropped it falls back to the palette underneath.
shoot_card
expect_at_least "$mean" 800 "the card's averaged bar"
expect_none "$palette" "the palette painted the card's bar over the mean"

# The control: the same card under a palette it has to fall back to, which proves the assertion above is not vacuous.
configure fixed 'title_contrast = false' '#FF00FFFF' '#202020FF'
shoot_card
expect_at_least "$palette" 800 "the card's palette bar in fixed mode"

echo "an overview card paints the bar its window resolved, and the palette only when nothing was resolved"
