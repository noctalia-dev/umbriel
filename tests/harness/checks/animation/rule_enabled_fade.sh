#!/usr/bin/env bash
# harness: outputs=1
# A window rule can enable a window's open animation even when that animation is disabled globally: the matched window
# fades in while a window without such a rule appears at full opacity. When the event also has a global effect
# configured, the rule-enabled window inherits that effect instead of falling back to the built-in fade. Regression:
# prepare() must compile the built-in fade for rule-level enablement, and the inherited effect lookup must use the
# resolved per-window enablement.
set -euo pipefail

readonly CLIENT="${UMBRIEL_UNMAP_CLIENT:-./build-debug/tests/unmap-client}"
readonly IMAGE="$UMBRIEL_RUNTIME_DIR/rule-enabled-fade.png"
readonly DURATION_MS=5000

cat > "${UMBRIEL_CONFIG%/*}/inherit_red.glsl" <<'GLSL'
vec4 animation(vec2 uv) { return vec4(1.0, 0.0, 0.0, 1.0); }
GLSL

cat >> "$UMBRIEL_CONFIG" <<'EOF'

[colors]
backdrop = "#000000FF"

[appearance]
border_width = 0
outer_border_width = 0
corner_radius = 0

[appearance.shadow]
enabled = false

[animation]
duration_ms = 5000
curve = "linear"

[animation.windows_in]
enabled = false
style = "fade"
# EFFECT

[animation.windows_out]
enabled = false

[animation.windows_move]
enabled = false

[animation.dim_unfocused]
enabled = false

[effects.preset.inherit_red]
kind = "animation"
shader = "inherit_red.glsl"

[[window_rule]]
match.title = "^rule-enabled$"
default_floating = true
default_floating_size_px = { width = 400, height = 240 }
default_position = { x = 100, y = 180, anchor = "top_left" }
animation.windows_in.enabled = true

[[window_rule]]
match.title = "^global-off$"
default_floating = true
default_floating_size_px = { width = 400, height = 240 }
default_position = { x = 760, y = 180, anchor = "top_left" }

[[window_rule]]
match.title = "^inherit-target$"
default_floating = true
default_floating_size_px = { width = 400, height = 240 }
default_position = { x = 100, y = 440, anchor = "top_left" }
animation.windows_in.enabled = true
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

sample_blue() {
  grim "$IMAGE"
  "$UMBRIEL_PIXEL_PROBE" "$IMAGE" mean "40x40+$1+$2" | awk '{ print $3 }'
}

sample_rgb() {
  grim "$IMAGE"
  "$UMBRIEL_PIXEL_PROBE" "$IMAGE" mean "40x40+$1+$2" | awk '{ print $1, $2, $3 }'
}

# A window without a rule keeps the disabled global animation and is opaque from its first frame.
# Animation time only moves by clock-advance, so both windows sample at half their 5000 ms timeline.
"$UMBRIEL" clock-freeze
spawn global-off
spawn rule-enabled
"$UMBRIEL" clock-advance "$((DURATION_MS / 2))"
control=$(sample_blue 940 310)
target=$(sample_blue 280 280)

if ((control < 240)); then
  echo "control window with global animation disabled was not opaque: blue=$control"
  exit 1
fi
if ! ((target >= 90 && target <= 165)); then
  echo "rule-enabled window did not fade at half its timeline: blue=$target"
  exit 1
fi

# Configuring a global effect must not change the rule-enabled window's fade into that effect: the window inherits the
# event's effect even though the event is disabled globally, so it shows the shader's red output.
sed -i 's/^# EFFECT$/effect = "inherit_red"/' "$UMBRIEL_CONFIG"
"$UMBRIEL" msg config-reload > /dev/null
spawn inherit-target
"$UMBRIEL" clock-advance "$((DURATION_MS / 2))"
read -r inherit_red inherit_green inherit_blue <<< "$(sample_rgb 280 540)"
if ! ((inherit_red > 200 && inherit_green < 40 && inherit_blue < 40)); then
  echo "rule-enabled window did not inherit the event's global effect: rgb=$inherit_red $inherit_green $inherit_blue"
  exit 1
fi

echo "a window rule enabled a globally disabled animation: the matched window faded, the control stayed opaque, and a rule-enabled window inherited the event's global effect"
