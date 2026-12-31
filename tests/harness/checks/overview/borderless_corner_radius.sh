#!/usr/bin/env bash
# A borderless window with a positive corner_radius keeps its rounded corners on
# its overview card.
set -euo pipefail

readonly IMAGE="$UMBRIEL_RUNTIME_DIR/borderless-corner-radius.png"
readonly CLIENT_LOG="$UMBRIEL_RUNTIME_DIR/client.log"

cat >> "$UMBRIEL_CONFIG" <<'EOF'

[animation]
enabled = false

[appearance]
border_width = 0
outer_border_width = 0
corner_radius = 24

[appearance.shadow]
enabled = false

[appearance.blur]
enabled = false

[colors.overview]
background_tint = "#000000FF"
workspace_background = "#000000FF"

[overview]
titles = false
close_buttons = false
shortcuts = false
EOF
"$UMBRIEL" msg config-reload > /dev/null

FILL_COLOR=0xFF00FF00 "$UMBRIEL_UNMAP_CLIENT" borderless-corner 600 400 > "$CLIENT_LOG" 2>&1 &
for _ in $(seq 60); do
  grep -q '^mapped$' "$CLIENT_LOG" 2>/dev/null && break
  sleep 0.05
done
if ! grep -q '^mapped$' "$CLIENT_LOG"; then
  echo "client never mapped: $(cat "$CLIENT_LOG")"
  exit 1
fi
"$UMBRIEL" settle > /dev/null

"$UMBRIEL" msg overview-open > /dev/null
"$UMBRIEL" settle > /dev/null
grim "$IMAGE"

read -r x y w h <<< "$("$UMBRIEL_PIXEL_PROBE" "$IMAGE" bbox 'g > 0.8 && r < 0.1 && b < 0.1')"
if (( w < 100 || h < 100 )); then
  echo "overview card not found: bbox=($x,$y,$w,$h)"
  exit 1
fi

for corner in "tl:$x:$y" "tr:$((x + w - 1)):$y" "bl:$x:$((y + h - 1))" "br:$((x + w - 1)):$((y + h - 1))"; do
  IFS=: read -r name cx cy <<< "$corner"
  read -r r g b <<< "$("$UMBRIEL_PIXEL_PROBE" "$IMAGE" pixel "$cx" "$cy")"
  if (( r > 10 || g > 10 || b > 10 )); then
    echo "overview card $name corner was not rounded: pixel=($r,$g,$b) at ($cx,$cy) bbox=($x,$y,$w,$h)"
    exit 1
  fi
done

echo "borderless overview card kept rounded corners: bbox=($x,$y,$w,$h)"
