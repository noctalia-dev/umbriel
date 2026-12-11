#!/usr/bin/env bash
# A small configured radius describes the final outer edge. It must not grow by
# the total border width as the two color bands expand away from the content.
# Positive inner contours stay rounded, while zero preserves a square corner.
set -euo pipefail

readonly CLIENT="${UMBRIEL_UNMAP_CLIENT:-./build-debug/tests/unmap-client}"
readonly CLIENT_LOG="$UMBRIEL_RUNTIME_DIR/small-border-client.log"
readonly SCREENSHOT="$UMBRIEL_RUNTIME_DIR/small-border.png"
readonly TOTAL_WIDTH=9

cat >> "$UMBRIEL_CONFIG" <<'EOF'

[animation]
duration_ms = 1
curve = "linear"

[colors.border]
focused = "#00FF00"
unfocused = "#00FF00"
outer = "#FF0000"

[appearance]
border_width = 1
outer_border_width = 8
corner_radius = 1
EOF
"$UMBRIEL" msg config-reload > /dev/null

"$CLIENT" small-border 640 480 > "$CLIENT_LOG" 2>&1 &
for _ in $(seq 60); do
  grep -q '^mapped$' "$CLIENT_LOG" && break
  sleep 0.05
done
if ! grep -q '^mapped$' "$CLIENT_LOG"; then
  echo "small border client never mapped: $(cat "$CLIENT_LOG")"
  exit 1
fi
"$UMBRIEL" settle

window=$("$UMBRIEL" windows --json | jq -c '.[] | select(.title == "small-border")')
if [[ -z $window ]]; then
  echo "small border client was not registered: $("$UMBRIEL" windows --json)"
  exit 1
fi
x=$(jq -r '.x' <<< "$window")
y=$(jq -r '.y' <<< "$window")

grim -o HEADLESS-1 "$SCREENSHOT"
sample() {
  "$UMBRIEL_PIXEL_PROBE" "$SCREENSHOT" pixel "$1" "$2"
}

corner=$(sample "$((x - TOTAL_WIDTH))" "$((y - TOTAL_WIDTH))")
edge=$(sample "$((x + 20))" "$((y - TOTAL_WIDTH))")
read -r corner_red corner_green corner_blue <<< "$corner"
read -r edge_red edge_green edge_blue <<< "$edge"
if (( corner_red < 180 || corner_green > 5 || corner_blue > 5 ||
      edge_red < 250 || edge_green > 1 || edge_blue > 1 )); then
  echo "one-pixel outer radius grew with the border: corner=$corner edge=$edge window=$window"
  exit 1
fi

echo "one-pixel outer radius stayed independent of border width: corner=$corner edge=$edge"

sed -i 's/^corner_radius = 1$/corner_radius = 8/' "$UMBRIEL_CONFIG"
"$UMBRIEL" msg config-reload > /dev/null
"$UMBRIEL" settle
grim -o HEADLESS-1 "$SCREENSHOT"
rounded_inner=$(sample "$x" "$y")
read -r rounded_inner_red rounded_inner_green rounded_inner_blue <<< "$rounded_inner"
if (( rounded_inner_red > 10 || rounded_inner_green < 180 || rounded_inner_blue > 10 )); then
  echo "positive inner radius collapsed to square: corner=$rounded_inner window=$window"
  exit 1
fi

echo "eight-pixel outer radius kept its inner contour rounded: corner=$rounded_inner"

sed -i 's/^corner_radius = 8$/corner_radius = 0/' "$UMBRIEL_CONFIG"
"$UMBRIEL" msg config-reload > /dev/null
"$UMBRIEL" settle
grim -o HEADLESS-1 "$SCREENSHOT"
square_corner=$(sample "$((x - TOTAL_WIDTH))" "$((y - TOTAL_WIDTH))")
read -r square_red square_green square_blue <<< "$square_corner"
if (( square_red < 250 || square_green > 1 || square_blue > 1 )); then
  echo "zero-radius border lost its square outer corner: corner=$square_corner window=$window"
  exit 1
fi

echo "zero-radius border kept its square outer corner: corner=$square_corner"

# A dark client surface with opaque borders over a light wallpaper must not
# bleed wallpaper through the curved seam where the surface meets the border.
readonly WALLPAPER_LOG="$UMBRIEL_RUNTIME_DIR/wallpaper.log"
readonly SEAM_LOG="$UMBRIEL_RUNTIME_DIR/seam-client.log"
"$UMBRIEL_LAYER_CLIENT" HEADLESS-1 0 > "$WALLPAPER_LOG" 2>&1 &
for _ in $(seq 60); do
  grep -q '^ready$' "$WALLPAPER_LOG" 2>/dev/null && break
  sleep 0.02
done
grep -q '^ready$' "$WALLPAPER_LOG"
first_id=$(jq -r '.id' <<< "$window")
"$UMBRIEL" msg window-close "$first_id" > /dev/null
sed -i 's/^corner_radius = 0$/corner_radius = 21/; s/^outer_border_width = 8$/outer_border_width = 6/; s/^focused = .*/focused = "#000000"/; s/^unfocused = .*/unfocused = "#000000"/; s/^outer = .*/outer = "#000000"/' "$UMBRIEL_CONFIG"
"$UMBRIEL" msg config-reload > /dev/null

FOLLOW_CONFIGURES=1 FILL_COLOR=0xFF010101 "$CLIENT" seam-check 640 480 > "$SEAM_LOG" 2>&1 &
for _ in $(seq 60); do
  grep -q '^mapped$' "$SEAM_LOG" 2>/dev/null && break
  sleep 0.05
done
grep -q '^mapped$' "$SEAM_LOG"
"$UMBRIEL" settle

seam_win=$("$UMBRIEL" windows --json | jq -c '.[] | select(.title == "seam-check")')
sx=$(jq -r '.x' <<< "$seam_win")
sy=$(jq -r '.y' <<< "$seam_win")
grim -o HEADLESS-1 "$SCREENSHOT"
leaked=$("$UMBRIEL_PIXEL_PROBE" "$SCREENSHOT" count 'b > 0.06' "20x20+${sx}+${sy}")
if (( leaked > 0 )); then
  echo "wallpaper bled through the curved inner border seam: leaked=$leaked window=$seam_win"
  exit 1
fi

echo "opaque border kept the curved inner seam free of wallpaper bleed-through"

# Near-opaque window rules (e.g. opacity = 0.95) must also avoid a bright
# wallpaper seam at the curved inner border: 5% translucency yields b <= 0.04,
# while an untucked seam leaks > 0.15 blue from the #5577AA wallpaper.
cat >> "$UMBRIEL_CONFIG" <<'EOF'

[[window_rule]]
match.title = "seam-check"
opacity = 0.95
EOF
"$UMBRIEL" msg config-reload > /dev/null
"$UMBRIEL" settle
grim -o HEADLESS-1 "$SCREENSHOT"
leaked_near_opaque=$("$UMBRIEL_PIXEL_PROBE" "$SCREENSHOT" count 'b > 0.08' "20x20+${sx}+${sy}")
if (( leaked_near_opaque > 0 )); then
  echo "wallpaper bled through the curved inner seam at opacity=0.95: leaked=$leaked_near_opaque window=$seam_win"
  exit 1
fi

echo "near-opaque border kept the curved inner seam free of wallpaper bleed-through"
