#!/usr/bin/env bash
# The shade over an unfocused window reaches into the square corners where its content meets an attached tab bar.
set -euo pipefail
source "$UMBRIEL_HARNESS_LIB"
readonly FRAME="$UMBRIEL_RUNTIME_DIR/frame.png"

cat >> "$UMBRIEL_CONFIG" <<'EOC'

[animation]
enabled = false

[animation.dim_unfocused]
dim = 0.6

[layout.tabs]
default_display = "tabbed"

[layout.scrolling]
default_extent_fraction = 0.5

[appearance]
border_width = 4
corner_radius = 24

[appearance.tab_bar]
attach = "joined"
position = "top"
title_format = ""
height = 24

[colors]
backdrop = "#00FF00FF"

[colors.border]
focused = "#0000FFFF"
unfocused = "#0000FFFF"

[colors.tab_bar]
active = "#FF0000FF"
background = "#FF0000FF"
EOC
"$UMBRIEL" msg config-reload > /dev/null

for title in dimmed focused; do
  color=0xFFFFFFFF
  [[ $title == focused ]] && color=0xFF000000
  FILL_COLOR=$color RESIZE_FILL_COLOR=$color "$UMBRIEL_UNMAP_CLIENT" "$title" 300 200 > /dev/null 2>&1 &
  await_window "$title"
done

for attach in joined framed; do
  for position in top bottom left right; do
    sed -i "s/^attach = .*/attach = \"$attach\"/; s/^position = .*/position = \"$position\"/" "$UMBRIEL_CONFIG"
    "$UMBRIEL" msg config-reload > /dev/null
    "$UMBRIEL" settle
    grim "$FRAME"
    # The window is white, so dimmed it is grey.
    dimmed=$("$UMBRIEL_PIXEL_PROBE" "$FRAME" count 'r > 0.3 && r < 0.5 && g > 0.3 && g < 0.5 && b > 0.3 && b < 0.5')
    bright=$("$UMBRIEL_PIXEL_PROBE" "$FRAME" count 'r > 0.5 && g > 0.5 && b > 0.5')
    if ((dimmed == 0 || bright > 0)); then
      echo "$attach $position: $bright pixels of the unfocused window stay bright, and $dimmed are dimmed"
      exit 1
    fi
  done
done

echo "unfocused windows dimmed up to their attached tab bars"
