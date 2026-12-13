#!/usr/bin/env bash
# A startup fullscreen request that a placement rule cancels at map must still render the window. The rule's
# maximize-to-edges cancels the scheduled fullscreen, and the arrange that applies the rule is the opener's only
# arrange; the map must not hide it waiting for another one.
set -euo pipefail
source "$UMBRIEL_HARNESS_LIB"

readonly TITLE=fullscreen-cancelled-open
readonly CLIENT_LOG="$UMBRIEL_RUNTIME_DIR/fullscreen-cancelled-open.log"
readonly IMAGE="$UMBRIEL_RUNTIME_DIR/fullscreen-cancelled-open.png"

cat >> "$UMBRIEL_CONFIG" <<'EOF'

[layout]
mode = "scrolling"

[layout.scrolling]
default_extent_fraction = 0.5

# The failure is in the tiled opener's windows_in deferral. Keep it enabled so a disabled-animation
# configuration cannot mask the regression.
[animation]
enabled = true

[animation.windows_in]
enabled = true
style = "fade"
duration_ms = 100
curve = "linear"

[animation.windows_move]
enabled = false

[animation.windows_resize]
enabled = false

[colors]
backdrop = "#000000FF"

[[window_rule]]
match.title = "^fullscreen-cancelled-open$"
default_maximize_to_edges = true
default_scrolling_extent = 1.0
EOF
"$UMBRIEL" msg config-reload > /dev/null

# The helper requests fullscreen before the commit that maps it, the way an application opened with
# --fullscreen does, so the map itself carries the request the rule then cancels.
REQUEST_FULLSCREEN_BEFORE_MAP=1 FOLLOW_CONFIGURES=1 LOG_CONFIGURES=1 FILL_COLOR=0xFF0000FF \
  "$UMBRIEL_UNMAP_CLIENT" "$TITLE" 640 480 > "$CLIENT_LOG" 2>&1 &
await_lines "$CLIENT_LOG" 'mapped$' 1
"$UMBRIEL" settle > /dev/null

window=$("$UMBRIEL" windows --json | jq -c --arg title "$TITLE" '.[] | select(.title == $title)')
if ! jq -e '.active and .fullscreen == false and .maximized_to_edges and .visible and .focused' \
  <<< "$window" > /dev/null; then
  echo "the rule did not turn the startup fullscreen request into an edge-maximized tile: $window"
  exit 1
fi

grim "$IMAGE"
expected=$(jq -r '"\(.x) \(.y) \(.w) \(.h)"' <<< "$window")
actual=$("$UMBRIEL_PIXEL_PROBE" "$IMAGE" bbox 'b > 0.9 && r < 0.1 && g < 0.1')
if [[ $actual != "$expected" ]]; then
  echo "the window reports visible and focused but painted '$actual', expected '$expected': $window"
  exit 1
fi

echo "a placement rule that cancels a startup fullscreen request rendered the edge-maximized window"
