#!/usr/bin/env bash
# Four-finger swipe slots: the direction bound to overview_spread opens the window spread and the one bound to overview
# opens the workspace overview, each following the fingers; the opposite swipe closes each. Lifting resting fingers
# reopens an overview that is closing, and it browses workspaces like one that was just opened.
set -euo pipefail

readonly EVENTS="$UMBRIEL_RUNTIME_DIR/overview-events.log"

cat >> "$UMBRIEL_CONFIG" <<'EOF'

[animation]
enabled = false

[input.touchpad.gestures.four_finger]
up = "overview"
down = "overview_spread"

[output.HEADLESS-1]
workspaces = 3
EOF
"$UMBRIEL" msg config-reload > /dev/null

"$UMBRIEL_UNMAP_CLIENT" swipe-a 600 400 > /dev/null 2>&1 &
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

# $1 describes the swipe, $2 is a pattern for "<open> <mode>".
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
# $1 is 1 to move the fingers down, -1 to move them up.
swipe() {
  "$UMBRIEL" swipe-test begin "$time" 4 > /dev/null
  "$UMBRIEL" swipe-test update $((time + 10)) 0 $(($1 * 40)) > /dev/null
  "$UMBRIEL" swipe-test update $((time + 20)) 0 $(($1 * 400)) > /dev/null
  "$UMBRIEL" swipe-test end $((time + 30)) 0 > /dev/null
  time=$((time + 1000))
}

swipe 1
expect "a swipe down" "true spread"
swipe -1
expect "a swipe up in the spread" "false *"
swipe -1
expect "a swipe up" "true workspaces"
swipe 1
expect "a swipe down in the overview" "false *"

sed -i 's/^enabled = false/enabled = true/' "$UMBRIEL_CONFIG"
"$UMBRIEL" msg config-reload > /dev/null
"$UMBRIEL" clock-freeze
"$UMBRIEL" msg overview-open > /dev/null
"$UMBRIEL" clock-advance 2000
"$UMBRIEL" swipe-test begin "$time" 4 > /dev/null
"$UMBRIEL" swipe-test update $((time + 10)) 0 20 > /dev/null
"$UMBRIEL" msg overview-close > /dev/null
"$UMBRIEL" clock-advance 40
expect "closing under resting fingers" "false *"
"$UMBRIEL" swipe-test end $((time + 300)) 0 > /dev/null
"$UMBRIEL" clock-advance 2000
expect "lifting the fingers" "true workspaces"
"$UMBRIEL" msg workspace-next > /dev/null
"$UMBRIEL" msg workspace-next > /dev/null
"$UMBRIEL" msg overview-close > /dev/null
"$UMBRIEL" clock-advance 2000
previous=$("$UMBRIEL" workspaces --json | jq -r '.[] | select(.previous) | .index')
if [[ $previous != 1 ]]; then
  echo "browsing from 1 to 3 in the reopened overview should make 1 the previous workspace, got '$previous'"
  exit 1
fi
