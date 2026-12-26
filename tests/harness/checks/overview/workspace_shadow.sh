#!/usr/bin/env bash
set -euo pipefail

readonly LAYER="${UMBRIEL_LAYER_CLIENT:-./build-debug/tests/layer-client}"
readonly LAYER_LOG="$UMBRIEL_RUNTIME_DIR/shadow-background.log"
readonly AUTO="$UMBRIEL_RUNTIME_DIR/overview-shadow-auto.png"
readonly OFF="$UMBRIEL_RUNTIME_DIR/overview-shadow-off.png"
readonly ON="$UMBRIEL_RUNTIME_DIR/overview-shadow-on.png"
readonly BASE_CONFIG="$UMBRIEL_RUNTIME_DIR/shadow-base.toml"

cp "$UMBRIEL_CONFIG" "$BASE_CONFIG"
cat >> "$BASE_CONFIG" <<'EOF'

[colors]
shadow = "#000000FF"

[colors.overview]
background_tint = "#00000000"
workspace_background = "@BACKGROUND@"

[appearance]
corner_radius = 0

[appearance.blur]
enabled = false

[appearance.shadow]
enabled = true
softness = 20
offset_x = 0
offset_y = 0

[animation.overview]
enabled = false

[overview]
background_blur = false
shortcuts = false
workspace_wallpaper = false
workspace_shadow = @SHADOW@
EOF

configure() {
  sed -e "s/@BACKGROUND@/$1/" -e "s/@SHADOW@/$2/" "$BASE_CONFIG" > "$UMBRIEL_CONFIG"
  "$UMBRIEL" msg config-reload > /dev/null
}

sample_rgb() {
  "$UMBRIEL_PIXEL_PROBE" "$1" mean "$2"
}

assert_rgb() {
  local label=$1 shot=$2 x=$3 y=$4 want_r=$5 want_g=$6 want_b=$7
  local r g b
  read -r r g b <<< "$(sample_rgb "$shot" "8x8+$x+$y")"
  local dr=$((r - want_r)) dg=$((g - want_g)) db=$((b - want_b))
  dr=$((dr < 0 ? -dr : dr)); dg=$((dg < 0 ? -dg : dg)); db=$((db < 0 ? -db : db))
  if ((dr > 4 || dg > 4 || db > 4)); then
    echo "$label: sample at $x,$y is ($r,$g,$b), expected ($want_r,$want_g,$want_b)"
    exit 1
  fi
}

configure "#00000000" true
"$LAYER" HEADLESS-1 0 > "$LAYER_LOG" 2>&1 &
for _ in $(seq 60); do
  grep -q '^ready$' "$LAYER_LOG" && break
  sleep 0.02
done
if ! grep -q '^ready$' "$LAYER_LOG"; then
  echo "background layer never presented: $(cat "$LAYER_LOG")"
  exit 1
fi

open_shot() {
  "$UMBRIEL" msg overview-open > /dev/null
  "$UMBRIEL" settle
  grim "$1"
  "$UMBRIEL" msg overview-close > /dev/null
}

open_shot "$AUTO"
assert_rgb "transparent preview has no shadow" "$AUTO" 632 172 85 119 170
assert_rgb "transparent preview shows wallpaper" "$AUTO" 632 352 85 119 170

configure "#FF0000FF" false
open_shot "$OFF"
assert_rgb "workspace_shadow false leaves the edge clear" "$OFF" 632 172 85 119 170
assert_rgb "workspace_shadow false keeps the fill" "$OFF" 632 352 255 0 0

configure "#FF0000FF" true
open_shot "$ON"
assert_rgb "workspace_shadow true keeps the fill" "$ON" 632 352 255 0 0
read -r shadow_r shadow_g shadow_b <<< "$(sample_rgb "$ON" "8x8+632+172")"
if ((shadow_r > 75 || shadow_g > 109 || shadow_b > 160)); then
  echo "workspace preview shadow missing: sample at 632,172 is ($shadow_r,$shadow_g,$shadow_b)"
  exit 1
fi

echo "workspace preview shadows skip transparent backgrounds and follow workspace_shadow without touching window shadows"
