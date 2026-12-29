#!/usr/bin/env bash
# A native magenta icon appears only on opted-in spread cards, including with titles disabled.
set -euo pipefail
source "$UMBRIEL_HARNESS_LIB"

cat >> "$UMBRIEL_CONFIG" <<'TOML'
[animation]
enabled = false
[colors]
background = "#00FF00FF"
[overview]
shortcuts = false
titles = true
TOML
"$UMBRIEL" msg config-reload
"$UMBRIEL_TOPLEVEL_ICON_CLIENT" --hold > "$UMBRIEL_RUNTIME_DIR/icon.log" 2>&1 &
await_window toplevel-icon-test

readonly image="$UMBRIEL_RUNTIME_DIR/spread.png"
check_icon() {
  "$UMBRIEL" settle
  local x y w h width
  grim "$image"
  read -r x y w h < <("$UMBRIEL_PIXEL_PROBE" "$image" bbox 'r > 0.8 && g < 0.2 && b > 0.8')
  if ((w != $1 || h != $1)); then
    echo "expected a $1 px icon, got ${w}x${h} at $x,$y"
    exit 1
  fi
  IFS=x read -r width _ < <("$UMBRIEL_PIXEL_PROBE" "$image" size)
  if ((w > 0 && (x * 2 + w < width - 1 || x * 2 + w > width + 1))); then
    echo "icon not centered on the single card at x=$x"
    exit 1
  fi
  icon_bottom=$((y + h))
}

"$UMBRIEL" msg overview-open spread
check_icon 0
"$UMBRIEL" msg overview-close
cat >> "$UMBRIEL_CONFIG" <<'TOML'
[overview.spread]
show_app_icon = true
workspace_strip = false
TOML
"$UMBRIEL" msg config-reload
"$UMBRIEL" msg overview-open spread
check_icon 48
read -r _ title_y _ _ < <("$UMBRIEL_PIXEL_PROBE" "$image" bbox 'r < 0.2 && g > 0.8 && b < 0.2')
((icon_bottom < title_y)) || { echo "icon overlaps the title or the title is absent"; exit 1; }
"$UMBRIEL" msg overview-close
sed -i 's/^titles = true/titles = false/' "$UMBRIEL_CONFIG"
"$UMBRIEL" msg config-reload
"$UMBRIEL" msg overview-open spread
check_icon 48
((icon_bottom > title_y)) || { echo "hidden title still reserves space"; exit 1; }
"$UMBRIEL" msg overview-close
"$UMBRIEL" msg overview-open
check_icon 0
