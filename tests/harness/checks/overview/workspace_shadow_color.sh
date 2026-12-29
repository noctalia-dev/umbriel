#!/usr/bin/env bash
# [colors.overview] shadow overrides colors.shadow for workspace preview shadows and falls back to colors.shadow when
# omitted.
set -euo pipefail

readonly SCREENSHOT="$UMBRIEL_RUNTIME_DIR/overview-workspace-shadow-color.png"
readonly BASE="$UMBRIEL_RUNTIME_DIR/workspace-shadow-color-base.toml"
cp "$UMBRIEL_CONFIG" "$BASE"

configure() {
  local overview_shadow_line=$1
  cat "$BASE" - > "$UMBRIEL_CONFIG" <<EOF

[colors]
background = "#000000FF"
backdrop = "#000000FF"
shadow = "#00FF00FF"

[colors.overview]
background_tint = "#00000000"
workspace_background = "#000000FF"
$overview_shadow_line

[appearance]
corner_radius = 0

[appearance.shadow]
enabled = true
softness = 32
offset_x = 0
offset_y = 0

[overview]
zoom = 0.5
background_blur = false
workspace_wallpaper = false

[animation.overview]
enabled = false
EOF
  "$UMBRIEL" msg config-reload > /dev/null
}

sample_shadow() {
  # At 1280x720 and zoom=0.5 the active preview spans y=180..540. Sample immediately below its bottom edge.
  "$UMBRIEL_PIXEL_PROBE" "$SCREENSHOT" mean "16x8+632+542"
}

# Case 1: explicit colors.overview.shadow overrides colors.shadow (red vs green).
configure 'shadow = "#FF0000FF"'
"$UMBRIEL" msg overview-open > /dev/null
"$UMBRIEL" settle
grim "$SCREENSHOT"
read -r r g b <<< "$(sample_shadow)"
if ((r <= g + 30 || r <= b + 30 || r <= 40)); then
  echo "expected red overview shadow from colors.overview.shadow, got rgb=($r,$g,$b)"
  exit 1
fi
"$UMBRIEL" msg overview-close > /dev/null

# Case 2: omitting colors.overview.shadow falls back to colors.shadow (green).
configure ''
"$UMBRIEL" msg overview-open > /dev/null
"$UMBRIEL" settle
grim "$SCREENSHOT"
read -r r g b <<< "$(sample_shadow)"
if ((g <= r + 30 || g <= b + 30 || g <= 40)); then
  echo "expected green overview shadow fallback from colors.shadow, got rgb=($r,$g,$b)"
  exit 1
fi
