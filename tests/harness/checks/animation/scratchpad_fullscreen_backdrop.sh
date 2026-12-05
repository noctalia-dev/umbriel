#!/usr/bin/env bash
# Hiding a scratchpad that holds a fullscreen window fades its fullscreen backdrop with it, revealing the workspace
# behind instead of the backdrop color.
set -euo pipefail

readonly CLIENT="${UMBRIEL_UNMAP_CLIENT:-./build-debug/tests/unmap-client}"
readonly CONTROL_FIFO="$UMBRIEL_RUNTIME_DIR/scratch-fullscreen-control"
readonly CLIENT_LOG="$UMBRIEL_RUNTIME_DIR/scratch-fullscreen.log"
readonly SHOWN="$UMBRIEL_RUNTIME_DIR/scratch-fullscreen-shown.png"
readonly DURING="$UMBRIEL_RUNTIME_DIR/scratch-fullscreen-during.png"

# The scratchpad window keeps its 400x300 buffer, so (1200, 650) is fullscreen backdrop over the green window.
letterbox_green() {
  local green
  read -r _ green _ < <("$UMBRIEL_PIXEL_PROBE" "$1" pixel 1200 650)
  echo "$green"
}

cat >> "$UMBRIEL_CONFIG" <<'EOF'

[animation.windows_in]
enabled = false

[animation.scratchpad]
enabled = true
duration_ms = 2000
curve = "linear"
dim = 0.0
blur = false

[colors]
backdrop = "#000000FF"

[appearance]
border_width = 0
outer_border_width = 0
corner_radius = 0

[[scratchpad]]
name = "test"

[[window_rule]]
match.title = "^workspace-green$"
default_floating = true
default_floating_size_px = { width = 1280, height = 720 }
default_position = { x = 0, y = 0, anchor = "top_left" }

[[window_rule]]
match.title = "^scratch-video$"
default_scratchpad = "test"
EOF
"$UMBRIEL" msg config-reload > /dev/null

FILL_COLOR=0xFF00FF00 "$CLIENT" workspace-green 1280 720 > /dev/null 2>&1 &
mkfifo "$CONTROL_FIFO"
exec {control_fd}<>"$CONTROL_FIFO"
FILL_COLOR=0xFFFF0000 FULLSCREEN_ON_STDIN=1 LOG_CONFIGURES=1 "$CLIENT" scratch-video 400 300 \
  <&"$control_fd" > "$CLIENT_LOG" 2>&1 &
for _ in $(seq 60); do
  [[ $("$UMBRIEL" windows --json | jq 'length') -eq 2 ]] && break
  sleep 0.05
done

"$UMBRIEL" msg scratchpad-toggle test > /dev/null
printf f >&"$control_fd"
for _ in $(seq 60); do
  grep -q '^configured-state=.* fullscreen$' "$CLIENT_LOG" && break
  sleep 0.05
done
"$UMBRIEL" settle

grim "$SHOWN"
shown_green=$(letterbox_green "$SHOWN")
if (( shown_green > 10 )); then
  echo "shown fullscreen scratchpad window did not cover the workspace with its backdrop: green=$shown_green"
  exit 1
fi

"$UMBRIEL" clock-freeze
"$UMBRIEL" msg scratchpad-toggle test > /dev/null
"$UMBRIEL" clock-advance 1000
grim "$DURING"
during_green=$(letterbox_green "$DURING")
# Halfway through a linear fade, the workspace shows through at about 128.
if (( during_green < 80 )); then
  echo "fullscreen backdrop stayed opaque while its scratchpad faded: green=$during_green"
  exit 1
fi

echo "fullscreen scratchpad backdrop fades with its pad: green $shown_green -> $during_green"
