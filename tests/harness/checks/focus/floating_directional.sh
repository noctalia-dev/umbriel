#!/usr/bin/env bash
# Floating directional navigation stays in its layer, including with composite focus actions.
set -euo pipefail

readonly CLIENT="${UMBRIEL_UNMAP_CLIENT:-./build-debug/tests/unmap-client}"
readonly POINTER="${UMBRIEL_POINTER_CLIENT:-./build-debug/tests/pointer-client}"

wait_for_window() {
  local title=$1 query=$2
  local windows
  for _ in {1..40}; do
    windows=$("$UMBRIEL" windows --json)
    if jq -e --arg title "$title" "any(.[]; .title == \$title and ($query))" <<< "$windows" > /dev/null; then
      return 0
    fi
    sleep 0.1
  done
  echo "expected $title to satisfy $query: $windows" >&2
  return 1
}

spawn() {
  "$CLIENT" "$1" 120 100 > "$UMBRIEL_RUNTIME_DIR/$1.log" 2>&1 &
  wait_for_window "$1" ".floating == $2 and .focused"
}

step() {
  if ! "$UMBRIEL" msg "$1" > /dev/null; then
    echo "$1 failed while trying to focus $2: $("$UMBRIEL" windows --json)"
    return 1
  fi
  wait_for_window "$2" '.focused'
}

stay() {
  local error
  if error=$("$UMBRIEL" msg "$1" 2>&1); then
    echo "expected $1 to report an empty direction from $2: $error"
    return 1
  fi
  wait_for_window "$2" '.focused'
}

cat >> "$UMBRIEL_CONFIG" <<'TOML'

[layout]
mode = "master"

[animation]
duration_ms = 1
curve = "linear"

[overview]
shortcuts = false

[[window_rule]]
match.title = "^directional-float-"
default_floating = true
TOML
"$UMBRIEL" msg config-reload > /dev/null

spawn directional-tile false
spawn directional-float-top true
"$UMBRIEL" msg window-move-to top_left 780 300 > /dev/null
spawn directional-float-right true
"$UMBRIEL" msg window-move-to top_left 940 300 > /dev/null
spawn directional-float-bottom true
"$UMBRIEL" msg window-move-to top_left 780 510 > /dev/null
"$UMBRIEL" settle

step window-focus-up directional-float-top
stay window-focus-left directional-float-top
step window-focus-switch-floating directional-tile
stay window-focus-right directional-tile
step window-focus-switch-floating directional-float-top

step window-focus-or-output-right directional-float-right
step window-focus-left directional-float-top
step window-focus-or-workspace-down directional-float-bottom
"$UMBRIEL" msg window-focus-or-workspace-down > /dev/null
wait_for_window directional-float-bottom '.active == false'
step window-focus-or-workspace-up directional-float-bottom

# The pinned float is nearer to the bottom float but has no card in ordinary overview.
spawn directional-float-pinned true
"$UMBRIEL" msg window-move-to top_left 780 440 > /dev/null
"$UMBRIEL" msg window-toggle-pinned > /dev/null
wait_for_window directional-float-pinned '.pinned'
bottom_id=$("$UMBRIEL" windows --json | jq -er '.[] | select(.title == "directional-float-bottom") | .id')
"$UMBRIEL" msg window-focus "$bottom_id" > /dev/null
"$UMBRIEL" settle
"$UMBRIEL" msg overview-open > /dev/null
"$UMBRIEL" settle
"$POINTER" 1280 720 tap 103 # Up
wait_for_window directional-float-top '.active'
"$POINTER" 1280 720 tap 106 # Right
wait_for_window directional-float-right '.active'
"$UMBRIEL" msg overview-close > /dev/null
"$UMBRIEL" settle

pinned_id=$("$UMBRIEL" windows --json | jq -er '.[] | select(.title == "directional-float-pinned") | .id')
"$UMBRIEL" msg window-close "$pinned_id" > /dev/null
"$UMBRIEL" msg window-minimize "$bottom_id" > /dev/null
wait_for_window directional-float-bottom '.minimized'
step window-focus-left directional-float-top
stay window-focus-down directional-float-top
