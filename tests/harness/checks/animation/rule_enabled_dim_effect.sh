#!/usr/bin/env bash
# harness: outputs=1
# A rule can select the dimming animation shader for one window while the dim amount is zero and no global dimming
# shader is configured, and a focus change must still run that shader. Regression: the decision to start a focus
# transition must resolve the shader selection against the rules as they stand, not against a copy taken earlier.
set -euo pipefail
source "$UMBRIEL_HARNESS_LIB"

readonly IMAGE="$UMBRIEL_RUNTIME_DIR/rule-enabled-dim-effect.png"
readonly DURATION_MS=4000

cat > "$UMBRIEL_RUNTIME_DIR/dim_rule_red.glsl" <<'GLSL'
vec4 animation(vec2 uv) { return vec4(1.0, 0.0, 0.0, 1.0); }
GLSL

cat >> "$UMBRIEL_CONFIG" <<'CONFIG'

[colors]
backdrop = "#000000FF"

[appearance]
border_width = 0
outer_border_width = 0
corner_radius = 0

[appearance.title_bar]
mode = "off"

[appearance.shadow]
enabled = false

[animation]
enabled = true
duration_ms = 4000
curve = "linear"

[animation.windows_in]
enabled = false

[animation.windows_out]
enabled = false

[animation.windows_move]
enabled = false

[animation.border]
enabled = false

[animation.dim_unfocused]
enabled = true
duration_ms = 4000
curve = "linear"
dim = 0.0

[effects.preset.dim_rule_red]
kind = "animation"
shader = "dim_rule_red.glsl"

[[window_rule]]
match.title = "^dim-rule-target$"
default_floating = true
default_floating_size_px = { width = 300, height = 200 }
default_position = { x = 120, y = 120, anchor = "top_left" }
animation.dim_unfocused.effect = "dim_rule_red"

[[window_rule]]
match.title = "^dim-focus-target$"
match.is_focused = false
default_floating = true
default_floating_size_px = { width = 300, height = 200 }
default_position = { x = 120, y = 430, anchor = "top_left" }
animation.dim_unfocused.effect = "dim_rule_red"

[[window_rule]]
match.title = "^dim-focus-peer$"
default_floating = true
default_floating_size_px = { width = 300, height = 200 }
default_position = { x = 700, y = 430, anchor = "top_left" }

[[window_rule]]
match.title = "^dim-rule-peer$"
default_floating = true
default_floating_size_px = { width = 300, height = 200 }
default_position = { x = 700, y = 120, anchor = "top_left" }
CONFIG
"$UMBRIEL" msg config-reload > /dev/null

# Green content, so a rule-selected red shader that runs and one that never starts are unmistakable.
for title in dim-rule-target dim-rule-peer; do
  FILL_COLOR=0xFF00FF00 "$UMBRIEL_UNMAP_CLIENT" "$title" 300 200 > "$UMBRIEL_RUNTIME_DIR/$title.log" 2>&1 &
  await_window "$title"
done
for title in dim-focus-target dim-focus-peer; do
  FILL_COLOR=0xFF00FF00 "$UMBRIEL_UNMAP_CLIENT" "$title" 300 200 > "$UMBRIEL_RUNTIME_DIR/$title.log" 2>&1 &
  await_window "$title"
done

sample_center() {
  local window x y
  window=$(window_by_title "$1")
  x=$(jq -r '.x + (.w / 2 | floor) - 20' <<< "$window")
  y=$(jq -r '.y + (.h / 2 | floor) - 20' <<< "$window")
  grim "$IMAGE"
  "$UMBRIEL_PIXEL_PROBE" "$IMAGE" mean "40x40+$x+$y"
}

# Focus the first window, let that transition settle, then move focus to the second and return the third's centre
# colour halfway through the transition away. Animation time only moves by clock-advance.
focus_away() {
  "$UMBRIEL" msg window-focus "$(window_by_title "$1" | jq -r .id)" > /dev/null
  "$UMBRIEL" clock-advance "$DURATION_MS"
  "$UMBRIEL" msg window-focus "$(window_by_title "$2" | jq -r .id)" > /dev/null
  "$UMBRIEL" clock-advance "$((DURATION_MS / 2))"
  sample_center "$3"
}

assert_red() {
  local red green blue
  read -r red green blue <<< "$2"
  if ! ((red > 200 && green < 40 && blue < 40)); then
    echo "$1: rgb=$red $green $blue"
    exit 1
  fi
}

"$UMBRIEL" clock-freeze
assert_red "a rule-selected dimming shader did not start a focus transition at dim = 0.0" \
  "$(focus_away dim-rule-target dim-rule-peer dim-rule-target)"

# A rule that matches on focus state changes its selection exactly as the focus moves, which is when the transition is
# decided: focusing dim-focus-target leaves the rule unmatched, so the shift away must still start
# the shader that the moved focus now selects.
assert_red "a focus-dependent dimming rule did not start the transition away from the window" \
  "$(focus_away dim-focus-target dim-focus-peer dim-focus-target)"

echo "a rule-selected dimming shader started focus transitions with a zero dim amount, including a focus-dependent rule"
