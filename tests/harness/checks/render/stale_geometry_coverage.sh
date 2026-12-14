#!/usr/bin/env bash
# harness: outputs=2
# Electron acks a configure, redraws at the configured size, and leaves set_window_geometry at its previous size, for
# good. Presenting that stale box crops away the content the client just drew and leaves the window occupying a
# fraction of its tile, with no way to resize it back. Such a window must be presented, and reported, at the size it
# was configured to whenever its surface holds those pixels.
set -euo pipefail

readonly CLIENT="${UMBRIEL_SUBSURFACE_CLIENT:-./build-debug/tests/subsurface-client}"
readonly CLIENT_LOG="$UMBRIEL_RUNTIME_DIR/stale-geometry-client.log"
readonly SCREENSHOT="$UMBRIEL_RUNTIME_DIR/stale-geometry.png"
readonly WINDOW_SCREENSHOT="$UMBRIEL_RUNTIME_DIR/stale-geometry-window.png"
# The child is opaque blue except for a green square near its right edge.
readonly CONTENT_COLOR=0000FF
readonly MARKER='g > 0.9 && r < 0.1 && b < 0.1'

if [[ ! -x $CLIENT ]]; then
  echo "subsurface client is not built"
  exit 1
fi

cat >> "$UMBRIEL_CONFIG" <<'EOF'

[animation]
enabled = false

[overview]
zoom = 0.5
EOF
"$UMBRIEL" msg config-reload > /dev/null

field_of() {
  "$UMBRIEL" windows --json | jq -r --arg title stale-geometry ".[] | select(.title == \$title) | .$1"
}

pixel_color() {
  local r g b
  read -r r g b < <("$UMBRIEL_PIXEL_PROBE" "$1" pixel "$2" "$3")
  printf '%02X%02X%02X\n' "$r" "$g" "$b"
}

# "drew <size> geometry <size>": what the client painted, and the box it declared once and never updated.
drawn_size() {
  sed -n 's/^drew \([0-9]*x[0-9]*\) geometry [0-9]*x[0-9]*$/\1/p' "$CLIENT_LOG" | tail -1
}

pinned_size() {
  sed -n 's/^drew [0-9]*x[0-9]* geometry \([0-9]*x[0-9]*\)$/\1/p' "$CLIENT_LOG" | tail -1
}

# The first window in a scrolling column keeps the width it maps with, so the client pins its geometry to a narrow box
# before the layout ever widens it.
STALE_GEOMETRY=1 "$CLIENT" stale-geometry 400 300 > "$CLIENT_LOG" 2>&1 &
for _ in $(seq 60); do
  grep -qx mapped "$CLIENT_LOG" 2>/dev/null && break
  sleep 0.1
done
pinned=$(pinned_size)
if ! grep -qx mapped "$CLIENT_LOG" || [[ -z $pinned ]]; then
  echo "client never mapped with a pinned geometry: $(tr '\n' '|' < "$CLIENT_LOG")"
  exit 1
fi

# Full width is a configure the client answers with a wider buffer while its declared geometry stays behind.
"$UMBRIEL" msg window-toggle-maximize > /dev/null
for _ in $(seq 60); do
  [[ $(drawn_size) != "$pinned" ]] && break
  sleep 0.05
done
"$UMBRIEL" settle
drawn=$(drawn_size)
if [[ $(pinned_size) != "$pinned" ]]; then
  echo "client stopped pinning its geometry, so this check observes nothing: $(tr '\n' '|' < "$CLIENT_LOG")"
  exit 1
fi
if [[ $drawn == "$pinned" ]]; then
  echo "maximize did not configure a size past the pinned box: $(tr '\n' '|' < "$CLIENT_LOG")"
  exit 1
fi

# The listing reports what the window covers, not the box the client forgot to update.
reported="$(field_of w)x$(field_of h)"
if [[ $reported != "$drawn" ]]; then
  echo "windows listing reports $reported for a window drawn at $drawn, pinned at $pinned"
  exit 1
fi

x=$(field_of x)
y=$(field_of y)
pinned_w=${pinned%x*}
drawn_w=${drawn%x*}
grim "$SCREENSHOT"

# Inside the pinned box the content has always been drawn; past it is the region the stale box would crop.
control=$(pixel_color "$SCREENSHOT" "$((x + pinned_w / 2))" "$((y + 100))")
if [[ $control != "$CONTENT_COLOR" ]]; then
  echo "content missing inside the client's own geometry box: $control"
  exit 1
fi
for column in $((x + pinned_w + 10)) $((x + drawn_w - 1)); do
  beyond=$(pixel_color "$SCREENSHOT" "$column" "$((y + 100))")
  if [[ $beyond != "$CONTENT_COLOR" ]]; then
    echo "window cropped to its stale ${pinned} geometry: pixel at ${column},$((y + 100)) is $beyond"
    exit 1
  fi
done

# Toplevel capture uses its own isolated scene and must apply the same committed content bounds.
window_id=$(field_of id)
grim -T "$window_id" "$WINDOW_SCREENSHOT"
window_size=$("$UMBRIEL_PIXEL_PROBE" "$WINDOW_SCREENSHOT" size)
if [[ $window_size != "$drawn" ]]; then
  echo "toplevel capture reports $window_size for a window drawn at $drawn, pinned at $pinned"
  exit 1
fi
window_control=$(pixel_color "$WINDOW_SCREENSHOT" "$((pinned_w / 2))" 100)
if [[ $window_control != "$CONTENT_COLOR" ]]; then
  echo "toplevel capture missing content inside geometry box: $window_control"
  exit 1
fi
for column in $((pinned_w + 10)) $((drawn_w - 1)); do
  window_beyond=$(pixel_color "$WINDOW_SCREENSHOT" "$column" 100)
  if [[ $window_beyond != "$CONTENT_COLOR" ]]; then
    echo "toplevel capture cropped to stale ${pinned} geometry: pixel at ${column},100 is $window_beyond"
    exit 1
  fi
done

# Scaling from the pinned width stretches the child and pushes its right edge out of the card.
read -r _ _ desktop_w desktop_h < <("$UMBRIEL_PIXEL_PROBE" "$SCREENSHOT" bbox "$MARKER")
"$UMBRIEL" msg overview-open > /dev/null
"$UMBRIEL" settle
grim -o "$(field_of output)" "$SCREENSHOT"
read -r _ _ card_w card_h < <("$UMBRIEL_PIXEL_PROBE" "$SCREENSHOT" bbox "$MARKER")
if (( desktop_w == 0 || card_w * 2 != desktop_w || card_h * 2 != desktop_h )); then
  echo "marker is ${desktop_w}x${desktop_h} on the desktop and ${card_w}x${card_h} at half zoom, pinned at $pinned"
  exit 1
fi
"$UMBRIEL" msg overview-close > /dev/null
"$UMBRIEL" settle

# Moving focus off a fullscreen client must not center its stale geometry and push the pixels off the output.
"$UMBRIEL" msg window-toggle-fullscreen > /dev/null
"$UMBRIEL" settle
"$UMBRIEL" msg output-focus-next > /dev/null
"$UMBRIEL" settle
grim -o "$(field_of output)" "$SCREENSHOT"
if [[ $(field_of active) != false || $(field_of fullscreen) != true || $(drawn_size) != 1280x720 ]]; then
  echo "expected an inactive fullscreen client drawing at the output size: $(drawn_size)"
  exit 1
fi
if [[ $(pixel_color "$SCREENSHOT" 1 1) != "$CONTENT_COLOR" || "$(field_of w)x$(field_of h)" != 1280x720 ]]; then
  echo "fullscreen content did not cover the output after focus moved, pinned geometry: $pinned"
  exit 1
fi

echo "a window whose geometry lags its configure is presented, captured, and reported at ${drawn}, not cropped to ${pinned}"
