#!/usr/bin/env bash
# An opener that keeps focus elsewhere must not scroll the strip to its own fullscreen or edge-maximized column.
set -euo pipefail
source "$UMBRIEL_HARNESS_LIB"

readonly CLIENT="${UMBRIEL_UNMAP_CLIENT:-./build-debug/tests/unmap-client}"
readonly SHOT="$UMBRIEL_RUNTIME_DIR/unfocused-opening-reveal.png"
readonly PANEL_LOG="$UMBRIEL_RUNTIME_DIR/unfocused-opening-reveal-panel.log"

windows() { "$UMBRIEL" windows --json; }

field_of() {
  windows | jq -r --arg title "$1" --arg field "$2" '.[] | select(.title == $title) | .[$field]'
}

assert_active() {
  local title=$1
  if ! windows | jq -e --arg title "$title" 'any(.[]; .title == $title and .active)' >/dev/null; then
    echo "expected $title to own keyboard focus: $(windows)"
    return 1
  fi
}

assert_pixel() {
  local x=$1 y=$2 expected=$3 context=$4 actual
  actual=$("$UMBRIEL_PIXEL_PROBE" "$SHOT" pixel "$x" "$y")
  if [[ $actual != "$expected" ]]; then
    echo "$context: expected RGB $expected at $x,$y, got $actual"
    return 1
  fi
}

spawn_client() {
  local title=$1 color=$2
  env FOLLOW_CONFIGURES=1 FILL_COLOR="$color" "$CLIENT" "$title" 400 300 >"$UMBRIEL_RUNTIME_DIR/$title.log" 2>&1 &
  CLIENT_PID=$!
  await_window "$title"
}

stop_client() {
  kill -KILL "$CLIENT_PID" 2>/dev/null || true
  wait "$CLIENT_PID" 2>/dev/null || true
  await_window_closed "$1"
}

cat >>"$UMBRIEL_CONFIG" <<'EOF'

[animation]
enabled = false

[appearance]
border_width = 0
outer_border_width = 0
corner_radius = 0
[appearance.shadow]
enabled = false

[layout.scrolling]
default_extent_fraction = 0.5
center_focused = "always"
center_underfull_strip = false

[[window_rule]]
match.title = "^reveal-edges$"
default_maximize_to_edges = true
default_focused = false

[[window_rule]]
match.title = "^reveal-fullscreen$"
default_fullscreen = true
default_focused = false
EOF
"$UMBRIEL" msg config-reload >/dev/null

# A top-layer panel proves an unfocused fullscreen column stays below shell layers instead of covering them.
"$UMBRIEL_LAYER_CLIENT" HEADLESS-1 40 >"$PANEL_LOG" 2>&1 &
await_lines "$PANEL_LOG" ready 1 0.025
"$UMBRIEL" settle

spawn_client reveal-focus 0xFF0000FF
"$UMBRIEL" settle
assert_active reveal-focus
focused_x=$(field_of reveal-focus x)

spawn_client reveal-edges 0xFF00FF00
"$UMBRIEL" settle
assert_active reveal-focus
if [[ $(field_of reveal-edges maximized_to_edges) != true ]]; then
  echo "the unfocused opener did not open maximized to edges: $(windows)"
  exit 1
fi
if [[ $(field_of reveal-focus x) != "$focused_x" ]]; then
  echo "an unfocused edge-maximized opener scrolled the strip: $(windows)"
  exit 1
fi
grim -o HEADLESS-1 "$SHOT"
assert_pixel 500 360 '0 0 255' "an unfocused edge-maximized opener covered the focused window"
assert_pixel 1000 360 '0 255 0' "an unfocused edge-maximized opener is not beside the focused column"
assert_pixel 1200 20 '32 32 32' "an unfocused edge-maximized opener covered the top layer"

# An unfocused opener has no saved strip position. Leaving both fills should center it like the first window.
"$UMBRIEL" msg window-focus-right >/dev/null
"$UMBRIEL" settle
assert_active reveal-edges
for state in fullscreen maximized_to_edges; do
  "$UMBRIEL" msg window-toggle-fullscreen >/dev/null
  "$UMBRIEL" settle
  if [[ $(field_of reveal-edges "$state") != true ]]; then
    echo "expected reveal-edges to enter $state"
    exit 1
  fi
done
"$UMBRIEL" msg window-toggle-maximize-to-edges >/dev/null
"$UMBRIEL" settle
restored_x=$(field_of reveal-edges x)
if [[ $restored_x != "$focused_x" ]]; then
  echo "expected the restored window at x=$focused_x, got x=$restored_x"
  exit 1
fi

stop_client reveal-edges
"$UMBRIEL" settle
assert_active reveal-focus
focused_x=$(field_of reveal-focus x)

spawn_client reveal-fullscreen 0xFF00FF00
"$UMBRIEL" settle
assert_active reveal-focus
if [[ $(field_of reveal-fullscreen fullscreen) != true ]]; then
  echo "the unfocused opener did not open fullscreen: $(windows)"
  exit 1
fi
if [[ $(field_of reveal-focus x) != "$focused_x" ]]; then
  echo "an unfocused fullscreen opener scrolled the strip: $(windows)"
  exit 1
fi
grim -o HEADLESS-1 "$SHOT"
assert_pixel 500 360 '0 0 255' "an unfocused fullscreen opener covered the focused window"
assert_pixel 1000 360 '0 255 0' "an unfocused fullscreen opener is not beside the focused column"
assert_pixel 1200 20 '32 32 32' "an unfocused fullscreen opener covered the top layer"

echo "unfocused fullscreen and edge-maximized openers kept the focused scrolling column revealed and stayed below top layers"
