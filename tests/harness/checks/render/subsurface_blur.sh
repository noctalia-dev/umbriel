#!/usr/bin/env bash
# A window whose root surface is transparent while a translucent subsurface draws its content must still receive
# backdrop blur when ignore_alpha is non-zero (the default 0.5). The transparency mask must include subsurfaces of
# the root surface, not only the root surface buffer.
set -euo pipefail

source "$UMBRIEL_HARNESS_LIB"

readonly CLIENT="${UMBRIEL_SUBSURFACE_CLIENT:-./build-debug/tests/subsurface-client}"
readonly CLIENT_LOG="$UMBRIEL_RUNTIME_DIR/subsurface-blur.log"
readonly SHOT="$UMBRIEL_RUNTIME_DIR/subsurface-blur.png"

if [[ ! -x $CLIENT ]]; then
  echo "subsurface client not built at $CLIENT"
  exit 1
fi

cat >> "$UMBRIEL_CONFIG" <<'EOF'

[appearance]
border_width = 0
outer_border_width = 0
corner_radius = 0

[appearance.shadow]
enabled = false

[appearance.blur]
enabled = true
optimized = false
passes = 2
radius = 6
noise = 0.0
brightness = 1.0
contrast = 1.0
saturation = 1.0

[animation]
duration_ms = 1
curve = "linear"

[[window_rule]]
match.title = "^subsurface-blur$"
blur = true
blur_ignore_alpha = 0.4
default_floating = true
default_floating_size_px = { width = 400, height = 300 }
default_position = { x = 100, y = 100, anchor = "top_left" }
EOF
"$UMBRIEL" msg config-reload > /dev/null

# Full-screen dark wallpaper with a 200x200 bright green square at the top-left corner. The floating window starts at
# (100, 100), so the vertical edge at x = 200 crosses its interior and blur bleeds green past x = 200.
"$UMBRIEL_LAYER_CLIENT" HEADLESS-1 0 > "$UMBRIEL_RUNTIME_DIR/wallpaper.log" 2>&1 &
await_lines "$UMBRIEL_RUNTIME_DIR/wallpaper.log" ready 1
"$UMBRIEL_LAYER_CLIENT" HEADLESS-1 0 bottom-layer > "$UMBRIEL_RUNTIME_DIR/square.log" 2>&1 &
await_lines "$UMBRIEL_RUNTIME_DIR/square.log" ready 1

# TRANSLUCENT_CONTENT paints the root surface fully transparent (alpha 0) and the subsurface translucent purple
# (alpha 0.5), which clears blur_ignore_alpha = 0.4 only when subsurfaces contribute to the blur mask.
TRANSLUCENT_CONTENT=1 "$CLIENT" "subsurface-blur" > "$CLIENT_LOG" 2>&1 &
await_lines "$CLIENT_LOG" mapped 1

"$UMBRIEL" settle
grim "$SHOT"

# Just right of the green square's edge (x = 204, y = 150), the dark wallpaper has green ~18 and the translucent
# purple subsurface adds 0 green. With blur active, the blurred green square bleeds across the edge; without blur,
# green stays near the unblurred wallpaper's halved value (~9).
read -r _ green _ < <("$UMBRIEL_PIXEL_PROBE" "$SHOT" pixel 204 150)
if ((green < 35)); then
  echo "subsurface window did not blur backdrop across the edge at (204,150): green=$green"
  exit 1
fi

echo "translucent subsurface window blurs the backdrop with ignore_alpha=0.4 (green=$green at edge)"
