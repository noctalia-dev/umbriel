#!/usr/bin/env bash
# harness: outputs=1
# A window rule can enable a window's border colour animation even when that animation is disabled globally, and the
# matched window inherits the event's global effect instead of animating the plain colours. Regression: the inherited
# effect lookup must use the resolved per-window enablement for every per-window event, not just windows_in/windows_out.
set -euo pipefail

readonly CLIENT="${UMBRIEL_UNMAP_CLIENT:-./build-debug/tests/unmap-client}"
readonly IMAGE="$UMBRIEL_RUNTIME_DIR/rule-enabled-border.png"
readonly DURATION_MS=5000

cat > "${UMBRIEL_CONFIG%/*}/border_inherit_red.glsl" <<'GLSL'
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
duration_ms = 5000
curve = "linear"

[animation.border]
enabled = false
effect = "border_inherit_red"

[animation.windows_in]
enabled = false

[animation.windows_out]
enabled = false

[animation.windows_move]
enabled = false

[animation.dim_unfocused]
enabled = false

[effects.preset.border_inherit_red]
kind = "animation"
shader = "border_inherit_red.glsl"

[[window_rule]]
match.title = "^border-target$"
default_floating = true
default_floating_size_px = { width = 400, height = 240 }
default_position = { x = 100, y = 180, anchor = "top_left" }
animation.border.enabled = true

[[window_rule]]
match.title = "^border-peer$"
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

# Animation time only moves by clock-advance. Focus the target so its border settles on the focused colour, then move
# focus away: the rule-enabled border animation runs from focused to unfocused through the inherited effect.
"$UMBRIEL" clock-freeze
spawn border-target
spawn border-peer
"$UMBRIEL" msg window-focus "$(window_id border-target)" > /dev/null
"$UMBRIEL" clock-advance "$DURATION_MS"
"$UMBRIEL" msg window-focus "$(window_id border-peer)" > /dev/null
"$UMBRIEL" clock-advance "$((DURATION_MS / 2))"
read -r red green blue <<< "$(sample_rgb 280 177)"
if ! ((red > 200 && green < 40 && blue < 40)); then
  echo "rule-enabled border animation did not inherit the event's global effect: rgb=$red $green $blue"
  exit 1
fi

echo "a window rule enabled a globally disabled border animation and the matched window inherited the event's global effect"
