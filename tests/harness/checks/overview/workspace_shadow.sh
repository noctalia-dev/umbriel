#!/usr/bin/env bash
# [overview] shadow overrides [appearance.shadow].enabled for workspace previews without changing window card shadows
# or shadow geometry.
set -euo pipefail

readonly SCREENSHOT="$UMBRIEL_RUNTIME_DIR/overview-workspace-shadow.png"
readonly BASE="$UMBRIEL_RUNTIME_DIR/workspace-shadow-base.toml"
cp "$UMBRIEL_CONFIG" "$BASE"

configure() {
  local appearance_shadow=$1 overview_shadow=$2
  cat "$BASE" - > "$UMBRIEL_CONFIG" <<EOF

[colors]
shadow = "#000000FF"

[colors.overview]
background_tint = "#FFFFFFFF"
workspace_background = "#00000000"

[appearance.shadow]
enabled = $appearance_shadow
softness = 24
offset_x = 0
offset_y = 0

[appearance.blur]
enabled = false

[overview]
background_blur = false
workspace_wallpaper = false
shortcuts = false
titles = false
close_buttons = false
zoom = 0.5
shadow = $overview_shadow

[animation.overview]
enabled = false
EOF
  "$UMBRIEL" msg config-reload > /dev/null
}

sample_rgb() {
  "$UMBRIEL_PIXEL_PROBE" "$SCREENSHOT" mean "16x16+$1+$2"
}

capture_overview() {
  "$UMBRIEL" msg overview-close > /dev/null 2>&1 || true
  "$UMBRIEL" settle
  "$UMBRIEL" msg overview-open > /dev/null
  "$UMBRIEL" settle
  grim "$SCREENSHOT"
}

assert_no_shadow() {
  local label=$1
  local ref_r ref_g ref_b
  read -r ref_r ref_g ref_b <<< "$(sample_rgb 40 40)"
  if ((ref_r < 240 || ref_g < 240 || ref_b < 240)); then
    echo "$label: background reference is not white: ($ref_r,$ref_g,$ref_b)"
    exit 1
  fi
  for edge in "top:632:164" "bottom:632:540" "left:304:352" "right:960:352"; do
    IFS=: read -r name x y <<< "$edge"
    local r g b dr dg db
    read -r r g b <<< "$(sample_rgb "$x" "$y")"
    dr=$((ref_r - r)); dr=$((dr < 0 ? -dr : dr))
    dg=$((ref_g - g)); dg=$((dg < 0 ? -dg : dg))
    db=$((ref_b - b)); db=$((db < 0 ? -db : db))
    if ((dr > 2 || dg > 2 || db > 2)); then
      echo "$label: unexpected shadow at $name edge: ref=($ref_r,$ref_g,$ref_b) sample=($r,$g,$b)"
      exit 1
    fi
  done
}

assert_has_shadow() {
  local label=$1
  local ref_r ref_g ref_b
  read -r ref_r ref_g ref_b <<< "$(sample_rgb 40 40)"
  if ((ref_r < 240 || ref_g < 240 || ref_b < 240)); then
    echo "$label: background reference is not white: ($ref_r,$ref_g,$ref_b)"
    exit 1
  fi
  for edge in "top:632:164" "bottom:632:540" "left:304:352" "right:960:352"; do
    IFS=: read -r name x y <<< "$edge"
    local r g b drop
    read -r r g b <<< "$(sample_rgb "$x" "$y")"
    drop=$((ref_r - r))
    if ((drop < 10)); then
      echo "$label: missing shadow at $name edge: ref=($ref_r,$ref_g,$ref_b) sample=($r,$g,$b) drop=$drop"
      exit 1
    fi
  done
}

# a) Global shadow enabled + overview shadow disabled -> no shadow pixels outside transparent workspace preview.
configure true false
capture_overview
assert_no_shadow "appearance=true overview=false"

# b) Global shadow disabled + overview shadow enabled -> shadow pixels visible outside transparent workspace preview.
configure false true
capture_overview
assert_has_shadow "appearance=false overview=true"

echo "overview shadow override disables and enables workspace preview shadows independently of appearance.shadow"
