#!/usr/bin/env bash
# Touching tiled windows with rounded corners leave concave corner wedges where
# wallpaper leaks through. An opaque darkened mask derived from
# colors.border.unfocused should fill the attached-edge corner wedges while
# leaving free outer corners untouched.
set -euo pipefail

readonly CLIENT="${UMBRIEL_UNMAP_CLIENT:-./build-debug/tests/unmap-client}"
readonly WALLPAPER_LOG="$UMBRIEL_RUNTIME_DIR/corner-mask-wallpaper.log"
readonly LEFT_LOG="$UMBRIEL_RUNTIME_DIR/corner-mask-left.log"
readonly RIGHT_LOG="$UMBRIEL_RUNTIME_DIR/corner-mask-right.log"
readonly SCREENSHOT="$UMBRIEL_RUNTIME_DIR/corner-mask.png"
readonly BORDER_WIDTH=2
readonly CORNER_RADIUS=16

cat >> "$UMBRIEL_CONFIG" <<EOF

[animation]
duration_ms = 1
curve = "linear"

[layout]
mode = "dwindle"
gap = 0

[colors.border]
focused = "#00FF00"
unfocused = "#FF0000"
outer = "#000000"

[appearance]
border_width = $BORDER_WIDTH
outer_border_width = 0
corner_radius = $CORNER_RADIUS
EOF
"$UMBRIEL" msg config-reload > /dev/null

# Background wallpaper (#5577AA: R=85, G=119, B=170).
"$UMBRIEL_LAYER_CLIENT" HEADLESS-1 0 > "$WALLPAPER_LOG" 2>&1 &
for _ in $(seq 60); do
  grep -q '^ready$' "$WALLPAPER_LOG" 2>/dev/null && break
  sleep 0.02
done
grep -q '^ready$' "$WALLPAPER_LOG"

spawn_tile() {
  local title="$1"
  local log="$2"
  FOLLOW_CONFIGURES=1 FILL_COLOR=0xFF101010 "$CLIENT" "$title" 640 480 > "$log" 2>&1 &
  for _ in $(seq 60); do
    grep -q '^mapped$' "$log" 2>/dev/null && break
    sleep 0.05
  done
  if ! grep -q '^mapped$' "$log"; then
    echo "client $title never mapped: $(cat "$log")"
    exit 1
  fi
}

spawn_tile corner-left "$LEFT_LOG"
spawn_tile corner-right "$RIGHT_LOG"
"$UMBRIEL" settle

sample() {
  "$UMBRIEL_PIXEL_PROBE" "$SCREENSHOT" pixel "$1" "$2"
}

check_layout() {
  local mode="$1"
  "$UMBRIEL" msg workspace-set-layout "$mode" > /dev/null
  "$UMBRIEL" settle

  local left right lx ly lw
  left=$("$UMBRIEL" windows --json | jq -c '.[] | select(.title == "corner-left")')
  right=$("$UMBRIEL" windows --json | jq -c '.[] | select(.title == "corner-right")')
  if [[ -z $left || -z $right ]]; then
    echo "[$mode] missing tiled windows: $("$UMBRIEL" windows --json)"
    exit 1
  fi

  lx=$(jq -r '.x' <<< "$left")
  ly=$(jq -r '.y' <<< "$left")
  lw=$(jq -r '.w' <<< "$left")

  grim -o HEADLESS-1 "$SCREENSHOT"

  # Attached corner wedge: top-right outer corner of the left tile, right at the
  # shared vertical seam between the two rounded windows.
  local seam_x=$((lx + lw + BORDER_WIDTH - 1))
  local seam_y=$((ly - BORDER_WIDTH))
  local seam_px
  seam_px=$(sample "$seam_x" "$seam_y")
  read -r sr sg sb <<< "$seam_px"

  # Free outer corner: top-left outer corner of the left tile (must stay pure
  # wallpaper #5577AA).
  local free_x=$((lx - BORDER_WIDTH))
  local free_y=$((ly - BORDER_WIDTH))
  local free_px
  free_px=$(sample "$free_x" "$free_y")
  read -r fr fg fb <<< "$free_px"

  echo "[$mode] seam($seam_x,$seam_y)=$seam_px free($free_x,$free_y)=$free_px"

  # Expect opaque 0.5-darkened #FF0000 => approx (128, 0, 0) with no wallpaper leak.
  if (( sr < 115 || sr > 140 || sg > 5 || sb > 5 )); then
    echo "[$mode] attached corner wedge did not fill with opaque darkened unfocused border: seam=$seam_px"
    exit 1
  fi

  # Free outer corner must remain pure wallpaper #5577AA => (85, 119, 170).
  if (( fr < 75 || fr > 95 || fg < 109 || fg > 129 || fb < 160 || fb > 180 )); then
    echo "[$mode] free outer corner was altered: free=$free_px"
    exit 1
  fi
}

check_layout dwindle
check_layout master
check_layout scrolling

# Overview must also fill the attached corner wedge between touching tiles.
"$UMBRIEL" msg workspace-set-layout dwindle > /dev/null
"$UMBRIEL" settle
"$UMBRIEL" msg overview-open > /dev/null
"$UMBRIEL" settle
grim -o HEADLESS-1 "$SCREENSHOT"

read -r ox oy ow oh <<< "$("$UMBRIEL_PIXEL_PROBE" "$SCREENSHOT" bbox 'r > 0.8 && g < 0.1 && b < 0.1')"
if (( ow < 50 || oh < 50 )); then
  echo "[overview] unfocused tile border not found: bbox=($ox,$oy,$ow,$oh)"
  exit 1
fi
ov_seam_x=$((ox + ow - 1))
ov_seam_y=$oy
ov_seam_px=$(sample "$ov_seam_x" "$ov_seam_y")
read -r osr osg osb <<< "$ov_seam_px"
echo "[overview] bbox=($ox,$oy,$ow,$oh) seam($ov_seam_x,$ov_seam_y)=$ov_seam_px"
if (( osr < 115 || osr > 140 || osg > 5 || osb > 5 )); then
  echo "[overview] attached corner wedge did not fill with opaque darkened unfocused border: seam=$ov_seam_px"
  exit 1
fi

"$UMBRIEL" msg overview-close > /dev/null
"$UMBRIEL" settle

# Non-zero gap must remove the mask so the corner returns to raw wallpaper.
sed -i 's/^gap = 0$/gap = 8/' "$UMBRIEL_CONFIG"
"$UMBRIEL" msg config-reload > /dev/null
"$UMBRIEL" msg workspace-set-layout dwindle > /dev/null
"$UMBRIEL" settle

gapped_left=$("$UMBRIEL" windows --json | jq -c '.[] | select(.title == "corner-left")')
gx=$(jq -r '.x' <<< "$gapped_left")
gy=$(jq -r '.y' <<< "$gapped_left")
gw=$(jq -r '.w' <<< "$gapped_left")
grim -o HEADLESS-1 "$SCREENSHOT"
gapped_px=$(sample "$((gx + gw + BORDER_WIDTH - 1))" "$((gy - BORDER_WIDTH))")
read -r gr gg gb <<< "$gapped_px"
echo "[dwindle gap=8] corner=$gapped_px"
if (( gr < 70 || gr > 100 || gg < 100 || gg > 135 || gb < 150 || gb > 185 )); then
  echo "[dwindle gap=8] gapped corner stayed masked: corner=$gapped_px"
  exit 1
fi
