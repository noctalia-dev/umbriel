#!/usr/bin/env bash
# harness: outputs=1
# A reload that enables a window's border animation through a rule alone must prepare the shader that animation
# inherits, exactly as a rule enabled in the initial configuration does. Regression: the preparation invalidation must
# cover the enablement of movement, border and dimming, not only opening and closing.
set -euo pipefail

readonly CLIENT="${UMBRIEL_UNMAP_CLIENT:-./build-debug/tests/unmap-client}"
readonly IMAGE="$UMBRIEL_RUNTIME_DIR/rule-enabled-border-reload.png"
readonly DURATION_MS=5000

cat > "${UMBRIEL_CONFIG%/*}/border_reload_red.glsl" <<'GLSL'
vec4 animation(vec2 uv) { return vec4(1.0, 0.0, 0.0, 1.0); }
GLSL

cat >> "$UMBRIEL_CONFIG" <<'EOF'

[colors]
backdrop = "#000000FF"

[appearance]
border_width = 4
outer_border_width = 0
corner_radius = 0

[appearance.shadow]
enabled = false

[animation]
enabled = true
duration_ms = 5000
curve = "linear"

[animation.border]
enabled = false
effect = "border_reload_red"

[animation.windows_in]
enabled = false

[animation.windows_out]
enabled = false

[animation.windows_move]
enabled = false

[animation.dim_unfocused]
enabled = false

[effects.preset.border_reload_red]
kind = "animation"
shader = "border_reload_red.glsl"

[[window_rule]]
match.title = "^border-reload-target$"
default_floating = true
default_floating_size_px = { width = 400, height = 240 }
default_position = { x = 100, y = 180, anchor = "top_left" }
animation.border.enabled = false

[[window_rule]]
match.title = "^border-reload-peer$"
default_floating = true
default_floating_size_px = { width = 400, height = 240 }
default_position = { x = 760, y = 180, anchor = "top_left" }
EOF
"$UMBRIEL" msg config-reload > /dev/null

spawn() {
  FILL_COLOR=0xFF0000FF "$CLIENT" "$1" 400 240 > "$UMBRIEL_RUNTIME_DIR/$1.log" 2>&1 &
  for _ in $(seq 80); do
    if "$UMBRIEL" windows --json | jq -e --arg title "$1" 'any(.[]; .title == $title)' > /dev/null; then
      return 0
    fi
    sleep 0.025
  done
  echo "timed out waiting for $1" >&2
  return 1
}

window_id() {
  "$UMBRIEL" windows --json | jq -r --arg title "$1" '.[] | select(.title == $title) | .id'
}

sample_rgb() {
  grim "$IMAGE"
  "$UMBRIEL_PIXEL_PROBE" "$IMAGE" mean "40x4+$1+$2" | awk '{ print $1, $2, $3 }'
}

spawn border-reload-target
spawn border-reload-peer

# Only the matching rule enables the border animation, and only through this reload. No effect is named by the change,
# so the registry has to re-prepare from the enablement flag alone.
sed -i 's/^animation\.border\.enabled = false$/animation.border.enabled = true/' "$UMBRIEL_CONFIG"
"$UMBRIEL" msg config-reload > /dev/null

# Animation time only moves by clock-advance. Focus the target so its border settles on the focused colour, then move
# focus away: the rule-enabled border animation runs from focused to unfocused through the inherited effect.
"$UMBRIEL" clock-freeze
"$UMBRIEL" msg window-focus "$(window_id border-reload-target)" > /dev/null
"$UMBRIEL" clock-advance "$DURATION_MS"
"$UMBRIEL" msg window-focus "$(window_id border-reload-peer)" > /dev/null
"$UMBRIEL" clock-advance "$((DURATION_MS / 2))"
read -r red green blue <<< "$(sample_rgb 280 177)"
if ! ((red > 200 && green < 40 && blue < 40)); then
  echo "a rule-only reload that enabled a border animation did not prepare the effect it inherits: rgb=$red $green $blue"
  exit 1
fi

echo "a rule-only reload that enabled a border animation prepared the shader that animation inherits"
