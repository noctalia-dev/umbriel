#!/usr/bin/env bash
# harness: outputs=1
# A 1.5:1 render_scale should conserve linear-light coverage at different phases.
set -euo pipefail
source "$UMBRIEL_HARNESS_LIB"

readonly CLIENT="${UMBRIEL_FRACTIONAL_CLIENT:-./build-debug/tests/fractional-client}"
readonly CLIENT_LOG="$UMBRIEL_RUNTIME_DIR/downsample-box-client.log"
readonly WINDOW_TITLE="downsample-box"

cat >> "$UMBRIEL_CONFIG" <<'CONFIG'
[animation]
enabled = false
[appearance]
border_width = 0
outer_border_width = 0
corner_radius = 0
[appearance.blur]
enabled = false
[appearance.shadow]
enabled = false
[output.HEADLESS-1]
scale = 1.0
render_scale = 1.5

[[window_rule]]
match.title = "^downsample-box$"
default_floating = true
default_floating_size_px = { width = 400, height = 300 }
default_position = { x = 40, y = 40, anchor = "top_left" }
CONFIG
"$UMBRIEL" msg config-reload > /dev/null

"$CLIENT" downsample-box 400 300 > "$CLIENT_LOG" 2>&1 &
await_lines "$CLIENT_LOG" 'mapped ' 1
presented=$(grep '^mapped ' "$CLIENT_LOG" | tail -1)
if [[ $presented != *"buffer 600x450"* || $presented != *"scale 180/120"* ]]; then
  echo "the client did not render at render_scale 1.5 ($presented)"
  exit 1
fi
await_window "$WINDOW_TITLE"
IMAGE="$UMBRIEL_RUNTIME_DIR/downsample-box.png"
# Linear light of one 8-bit sRGB channel, in thousandths.
linear_milli() {
  awk -v c="$1" 'BEGIN { v = c / 255; v = v <= 0.04045 ? v / 12.92 : ((v + 0.055) / 1.055) ^ 2.4; printf "%d", v * 1000 + 0.5 }'
}
area_conserved() {
  local px=$1 red green blue g b
  read -r red green blue < <("$UMBRIEL_PIXEL_PROBE" "$IMAGE" pixel "$px" 190)
  [[ $green =~ ^[0-9]+$ && $blue =~ ^[0-9]+$ ]] || return 1
  g=$(linear_milli "$green")
  b=$(linear_milli "$blue")
  # The exact average sums to one texel of light; the pair reads 997 here, so a
  # 1% band leaves room for one readback rounding step. A tap blend reports the
  # encoded mix instead and misses it by 40%.
  ((g + b >= 990 && g + b <= 1010 && g >= 300 && b >= 300))
}
conserved=false
for _ in $(seq 30); do
  grim -o HEADLESS-1 "$IMAGE"
  if area_conserved 200 && area_conserved 201 && area_conserved 202; then
    conserved=true
    break
  fi
  sleep 0.1
done
if [[ $conserved != true ]]; then
  echo "box at 1.5:1 does not conserve light: px 200 shows $("$UMBRIEL_PIXEL_PROBE" "$IMAGE" pixel 200 190)"
  exit 1
fi
echo "box conserves light at a non-integer ratio"
