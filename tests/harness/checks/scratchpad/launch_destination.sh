#!/usr/bin/env bash
# launch_destination = "auto" opens a launch on the workspace while the pad shows one window and in the pad while it
# shows every window; "workspace" opens it on the workspace either way.
set -euo pipefail

readonly CLIENT="${UMBRIEL_UNMAP_CLIENT:-./build-debug/tests/unmap-client}"

cat >> "$UMBRIEL_CONFIG" <<'EOF'

[animation]
enabled = false

[[scratchpad]]
name = "auto"
launch_destination = "auto"

[[scratchpad]]
name = "away"
launch_destination = "workspace"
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

# `$1` is the launched window's title, `$2` the pad it should join, empty for the workspace.
launch() {
  "$UMBRIEL" msg spawn "exec '$CLIENT' '$1' 300 200 > '$UMBRIEL_RUNTIME_DIR/$1.log' 2>&1" > /dev/null
  wait_field "$1" active true
  [[ $(field "$1" scratchpad) == "$2" && $(field "$1" visible) == true ]] || {
    echo "$1 did not open visibly in '$2': $("$UMBRIEL" windows --json)"
    exit 1
  }
}

for pad in auto away; do
  for title in "$pad-a" "$pad-b"; do
    "$CLIENT" "$title" 300 200 > "$UMBRIEL_RUNTIME_DIR/$title.log" 2>&1 &
    wait_field "$title" active true
    "$UMBRIEL" msg window-move-to-scratchpad "$pad" > /dev/null
    wait_field "$title" scratchpad "$pad"
  done
done

"$UMBRIEL" msg scratchpad-window-cycle auto > /dev/null
"$UMBRIEL" settle
launch auto-one ""
# Focus on the launched workspace window dismisses the modal pad, as a click behind it would.
wait_field auto-a visible false

"$UMBRIEL" msg scratchpad-toggle auto > /dev/null
wait_field auto-a visible true
launch auto-all auto

"$UMBRIEL" msg scratchpad-toggle away > /dev/null
wait_field away-a visible true
launch away-all ""

echo "auto opened a launch on the workspace while one window showed and in the pad while all did; workspace always did"
