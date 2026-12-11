#!/usr/bin/env bash
# A multilevel blur stores each reduced image in the top-left of a full-size effect texture. Sampling at the right and
# bottom of that reduced image must duplicate its edge texels rather than read the unused remainder of the texture.
set -euo pipefail

readonly LAYER="${UMBRIEL_LAYER_CLIENT:-./build-debug/tests/layer-client}"
readonly LAYER_LOG="$UMBRIEL_RUNTIME_DIR/blur-background.log"
readonly SCREENSHOT="$UMBRIEL_RUNTIME_DIR/overview-blur-edges.png"

readonly BASE="$UMBRIEL_RUNTIME_DIR/blur-base.toml"
cp "$UMBRIEL_CONFIG" "$BASE"

configure() {
  local optimized=$1 fill=$2 brightness=$3 animate=$4
  cat "$BASE" - > "$UMBRIEL_CONFIG" <<EOF

[colors.overview]
background_tint = "#00000000"
workspace_background = "$fill"

[appearance.shadow]
enabled = false

[appearance.blur]
enabled = true
optimized = $optimized
passes = 3
radius = 12
noise = 0.0
brightness = $brightness
contrast = 1.0
saturation = 1.0

[overview]
background_blur = true
# The centre sample is the blur reference, so the workspace preview must not mirror the wallpaper over it.
workspace_wallpaper = false

[animation.overview]
enabled = $animate
curve = "linear"
duration_ms = 5000
EOF
  "$UMBRIEL" msg config-reload > /dev/null
}

configure true '#00000000' 1.0 false

"$LAYER" HEADLESS-1 0 > "$LAYER_LOG" 2>&1 &
for _ in $(seq 60); do
  grep -q '^ready$' "$LAYER_LOG" && break
  sleep 0.02
done
if ! grep -q '^ready$' "$LAYER_LOG"; then
  echo "blur background layer never presented: $(cat "$LAYER_LOG")"
  exit 1
fi

"$UMBRIEL" msg overview-open > /dev/null
"$UMBRIEL" settle
grim "$SCREENSHOT"

sample_rgb() {
  "$UMBRIEL_PIXEL_PROBE" "$SCREENSHOT" mean "16x16+$1+$2"
}

read -r center_r center_g center_b <<< "$(sample_rgb 632 352)"
assert_close() {
  local name=$1 x=$2 y=$3
  local r g b dr dg db
  read -r r g b <<< "$(sample_rgb "$x" "$y")"
  dr=$((r - center_r)); dr=$((dr < 0 ? -dr : dr))
  dg=$((g - center_g)); dg=$((dg < 0 ? -dg : dg))
  db=$((b - center_b)); db=$((db < 0 ? -db : db))
  if ((dr > 3 || dg > 3 || db > 3)); then
    echo "$name blur edge differs from center: center=($center_r,$center_g,$center_b) edge=($r,$g,$b)"
    exit 1
  fi
}

assert_close right 1264 352
assert_close bottom 632 704
assert_close corner 1264 704

# The preview becomes opaque on the last frame. Live blur outside it must still sample the blue wallpaper
# underneath, not red pixels left by the previous frame. At half zoom the preview starts at (320,180).
"$UMBRIEL" msg overview-close > /dev/null
configure false '#FF0000FF' 0.5 true
"$UMBRIEL" clock-freeze
"$UMBRIEL" msg overview-open > /dev/null
"$UMBRIEL" clock-advance 4999
grim "$SCREENSHOT"
read -r center_r center_g center_b <<< "$(sample_rgb 40 40)"
if ((center_b >= 160)); then
  echo "live blur did not darken the wallpaper: blue=$center_b"
  exit 1
fi
assert_close opening 632 164
"$UMBRIEL" clock-advance 1
grim "$SCREENSHOT"
assert_close top 632 164
assert_close left 304 352
assert_close right 960 352
assert_close bottom 632 540

echo "overview blur stays uniform at output edges and around the settled preview"
