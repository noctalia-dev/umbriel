#!/usr/bin/env bash
# harness: outputs=2
# Closing an emptied capture_launches = false pad from the other output leaves keyboard focus where it was.
set -euo pipefail

readonly CLIENT="${UMBRIEL_UNMAP_CLIENT:-./build-debug/tests/unmap-client}"
readonly POINTER="${UMBRIEL_POINTER_CLIENT:-./build-debug/tests/pointer-client}"

cat >> "$UMBRIEL_CONFIG" <<'EOF'

[animation]
enabled = false

[input.focus]
follows_mouse = "off"

[[scratchpad]]
name = "closed"
capture_launches = false

[[scratchpad]]
name = "nonmodal"
modal = false
capture_launches = false
EOF
"$UMBRIEL" msg config-reload > /dev/null

field() {
  "$UMBRIEL" windows --json | jq -r --arg title "$1" --arg key "$2" '.[] | select(.title == $title) | .[$key]'
}

wait_field() {
  local actual=
  for _ in $(seq 80); do
    actual=$(field "$1" "$2")
    [[ $actual == "$3" ]] && return 0
    sleep 0.05
  done
  echo "expected $1 $2=$3, got '$actual': $("$UMBRIEL" windows --json)"
  exit 1
}

# `$1` is the title, `$2` the x of the output it opens on.
open_at() {
  "$POINTER" 2560 720 move "$2" 360
  "$CLIENT" "$1" 300 200 > "$UMBRIEL_RUNTIME_DIR/$1.log" 2>&1 &
  wait_field "$1" active true
}

open_at home-pad 640
open_at home-focus 1920
open_at member 640
"$UMBRIEL" msg window-move-to-scratchpad closed > /dev/null
"$UMBRIEL" msg scratchpad-toggle closed > /dev/null
wait_field member visible true
kill "$(field member pid)"
wait_field member title ""

"$POINTER" 2560 720 move 1920 360
"$UMBRIEL" msg window-focus "$(field home-focus id)" > /dev/null
wait_field home-focus active true
"$UMBRIEL" msg scratchpad-toggle closed > /dev/null
"$UMBRIEL" settle
focused=$("$UMBRIEL" focused-window -j | jq -r .title)
[[ $focused == home-focus ]] || {
  echo "closing the empty pad from the other output moved focus to '$focused': $("$UMBRIEL" windows --json)"
  exit 1
}

open_at member-nonmodal 640
"$UMBRIEL" msg window-move-to-scratchpad nonmodal > /dev/null
"$UMBRIEL" msg scratchpad-toggle nonmodal > /dev/null
wait_field member-nonmodal visible true
kill "$(field member-nonmodal pid)"
wait_field member-nonmodal title ""

"$UMBRIEL" msg window-focus "$(field home-pad id)" > /dev/null
wait_field home-pad active true
"$POINTER" 2560 720 move 1920 360
"$UMBRIEL" msg scratchpad-toggle nonmodal > /dev/null
"$UMBRIEL" settle
focused=$("$UMBRIEL" focused-window -j | jq -r .title)
[[ $focused == home-pad ]] || {
  echo "closing a non-modal empty pad from the other output moved focus to '$focused': $("$UMBRIEL" windows --json)"
  exit 1
}

echo "closing an emptied pad from the other output left keyboard focus unchanged"
