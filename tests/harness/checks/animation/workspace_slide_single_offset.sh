#!/usr/bin/env bash
# During a workspace slide, view presentation stays tree-local so the workspace
# tree's fractional transform applies the slide offset exactly once. At 750 ms
# into a 1000 ms linear horizontal slide into workspace 2 (+320 px on a 1280 px
# output), the right-half tiled window (x=640) sits at [960, 1280] on screen
# (single offset) rather than [1280, 1920] (double offset, off-screen). Toggling
# fullscreen must therefore see both windows in output space and exit the
# obscuring fullscreen instead of fullscreening the hidden focused window.
set -euo pipefail

readonly CLIENT="${UMBRIEL_UNMAP_CLIENT:-./build-debug/tests/unmap-client}"

cat >> "$UMBRIEL_CONFIG" <<'EOF'

[output."HEADLESS-1"]
scale = 1.0
workspaces = 2
workspace_axis = "horizontal"

[layout]
mode = "dwindle"
gap = 0
new_exits_fullscreen = []

[appearance]
border_width = 0
outer_border_width = 0

[animation]
enabled = true

[animation.workspaces]
duration_ms = 1000
curve = "linear"
EOF
"$UMBRIEL" msg config-reload > /dev/null

wait_for_query() {
  local query=$1 message=$2 windows=
  for _ in $(seq 60); do
    windows=$("$UMBRIEL" windows --json)
    jq -e "$query" <<< "$windows" > /dev/null && return 0
    sleep 0.1
  done
  echo "$message: $windows"
  return 1
}

wait_for_fullscreen_query() {
  local query=$1 message=$2 state=
  for _ in $(seq 60); do
    state=$("$UMBRIEL" tearing --json)
    jq -e "$query" <<< "$state" > /dev/null && return 0
    sleep 0.1
  done
  echo "$message: $state"
  return 1
}

"$UMBRIEL" msg workspace-switch --index 2 > /dev/null
"$UMBRIEL" settle

"$CLIENT" slide-fs-cover > /dev/null 2>&1 &
wait_for_query \
  '[.[] | select(.title == "slide-fs-cover")] | length == 1' \
  "cover window did not map"

"$UMBRIEL" msg window-toggle-fullscreen > /dev/null
wait_for_fullscreen_query \
  '[.surfaces[] | select(.title == "slide-fs-cover" and .fullscreen)] | length == 1' \
  "cover window did not enter fullscreen"

"$CLIENT" slide-fs-hidden > /dev/null 2>&1 &
wait_for_query \
  'length == 2 and ([.[] | select(.title == "slide-fs-hidden" and .focused)] | length == 1)' \
  "hidden window did not map with focus beneath fullscreen"
wait_for_fullscreen_query \
  '([.surfaces[] | select(.title == "slide-fs-cover") | .fullscreen] == [true])
    and ([.surfaces[] | select(.title == "slide-fs-hidden") | .fullscreen] == [false])' \
  "mapping hidden window changed fullscreen state"

"$UMBRIEL" msg workspace-switch --index 1 > /dev/null
"$UMBRIEL" settle

"$UMBRIEL" clock-freeze
"$UMBRIEL" msg workspace-switch --index 2 > /dev/null
"$UMBRIEL" clock-advance 750

"$UMBRIEL" msg window-toggle-fullscreen > /dev/null
"$UMBRIEL" clock-advance 1000
"$UMBRIEL" clock-resume
"$UMBRIEL" settle

wait_for_fullscreen_query \
  '(.surfaces | length) == 2 and all(.surfaces[]; .fullscreen == false)' \
  "toggle-fullscreen mid-slide did not exit the obscuring fullscreen (possible 2x slide offset)"
wait_for_query \
  '[.[] | select(.title == "slide-fs-hidden" and .focused)] | length == 1' \
  "leaving obscuring fullscreen mid-slide changed focus"

echo "workspace slide applies single offset to fractionalPresentedBox during mid-slide fullscreen toggle"
