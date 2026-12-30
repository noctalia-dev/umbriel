#!/usr/bin/env bash
# Pinch slots: a four-finger pinch drives the workspace overview and a three-finger pinch drives the spread, opening on
# pinching in and closing on spreading. A config reload cancels a pinch mid-gesture without later updates reopening the
# overview, and cancelling the pinch closes what it partly opened.
set -euo pipefail

readonly EVENTS="$UMBRIEL_RUNTIME_DIR/overview-events.log"

cat >> "$UMBRIEL_CONFIG" <<'EOF'

[animation]
enabled = false

[input.touchpad.gestures.four_finger]
pinch = "overview"

[input.touchpad.gestures.three_finger]
pinch = "overview_spread"

[overview]
zoom = 0.75

[output.HEADLESS-1]
workspaces = 3
EOF
"$UMBRIEL" msg config-reload > /dev/null

"$UMBRIEL_UNMAP_CLIENT" pinch-a 600 400 > /dev/null 2>&1 &
for _ in $(seq 60); do
  [[ $("$UMBRIEL" windows --json | jq length) == 1 ]] && break
  sleep 0.05
done

"$UMBRIEL" subscribe overview > "$EVENTS" &
for _ in $(seq 60); do
  [[ -s $EVENTS ]] && break
  sleep 0.05
done

state() { jq -s -r 'map(select(.event == "overview")) | last | "\(.data.open) \(.data.mode)"' "$EVENTS"; }

# $1 describes the pinch, $2 is a pattern for "<open> <mode>".
expect() {
  for _ in $(seq 60); do
    # shellcheck disable=SC2053
    [[ $(state) == $2 ]] && return 0
    sleep 0.05
  done
  echo "after $1: expected '$2', got '$(state)'"
  return 1
}

time=1000
# $1 fingers, $2 absolute scale at the end of the pinch.
pinch() {
  "$UMBRIEL" pinch-test begin "$time" "$1" > /dev/null
  "$UMBRIEL" pinch-test update $((time + 10)) "$2" > /dev/null
  "$UMBRIEL" pinch-test update $((time + 20)) "$2" > /dev/null
  "$UMBRIEL" pinch-test end $((time + 30)) 0 > /dev/null
  time=$((time + 1000))
}

pinch 4 0.75
expect "a four-finger pinch in" "true workspaces"
pinch 4 1.25
expect "a four-finger pinch out in the overview" "false *"
pinch 3 0.75
expect "a three-finger pinch in" "true spread"
pinch 3 1.25
expect "a three-finger pinch out in the spread" "false *"

# A config reload cancels the overview mid-pinch; later updates of the same pinch must not reopen it.
"$UMBRIEL" pinch-test begin "$time" 4 > /dev/null
"$UMBRIEL" pinch-test update $((time + 10)) 0.9 > /dev/null
expect "a partial overview pinch" "true workspaces"
sed -i 's/^zoom = 0.75/zoom = 0.7/' "$UMBRIEL_CONFIG"
"$UMBRIEL" msg config-reload > /dev/null
expect "a config reload mid-pinch" "false *"
"$UMBRIEL" pinch-test update $((time + 20)) 0.5 > /dev/null
"$UMBRIEL" settle
expect "an update after the reload cancelled the pinch" "false *"
"$UMBRIEL" pinch-test end $((time + 30)) 0 > /dev/null
expect "the cancelled pinch ending" "false *"

# Cancelling a pinch closes a partly opened overview.
time=$((time + 1000))
"$UMBRIEL" pinch-test begin "$time" 4 > /dev/null
"$UMBRIEL" pinch-test update $((time + 10)) 0.9 > /dev/null
expect "a second partial overview pinch" "true workspaces"
"$UMBRIEL" pinch-test end $((time + 20)) 1 > /dev/null
expect "cancelling the pinch" "false *"

echo 'pinches drive the overview modes, close on the opposite pinch, and stay cancelled through reload or end cancellation'
