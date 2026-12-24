#!/usr/bin/env bash
# harness: outputs=2
# Many monitors disconnect a few seconds after DPMS cuts their signal and return at once. One that was powered off
# must come back dark, and light up on input or dpms-on. One that was on, or whose off state was cleared while it was
# gone, must come back lit.
set -euo pipefail

POINTER=${UMBRIEL_POINTER_CLIENT:-./build-debug/tests/pointer-client}

names() { "$UMBRIEL" outputs --json | jq -r '[.[] | select(.powered) | .name] | sort | join(" ")'; }

expect_lit() {
  local expected=$1 what=$2 got=
  for _ in $(seq 30); do
    got=$(names)
    [[ $got == "$expected" ]] && return 0
    sleep 0.1
  done
  echo "$what: expected lit outputs '$expected', got '$got'"
  exit 1
}

unplug() { "$UMBRIEL" output-destroy "$1" > /dev/null; }
plug() { "$UMBRIEL" output-create "$1" > /dev/null; }

both="HEADLESS-1 HEADLESS-2"
expect_lit "$both" "start"

unplug HEADLESS-2
plug HEADLESS-2
expect_lit "$both" "a lit monitor returns"

# Every monitor off and gone, twice over: still dark, then input wakes both.
"$UMBRIEL" msg dpms-off > /dev/null
for _ in 1 2; do
  unplug HEADLESS-1
  plug HEADLESS-1
done
unplug HEADLESS-2
plug HEADLESS-2
sleep 0.3 # real time: an output that wrongly lights up does so on its own
expect_lit "" "powered-off monitors return"
"$POINTER" 2560 720 move 20 20
expect_lit "$both" "input after the return"

# Returned dark, then named dpms-on.
"$UMBRIEL" msg dpms-off HEADLESS-2 > /dev/null
unplug HEADLESS-2
plug HEADLESS-2
sleep 0.3 # real time: an output that wrongly lights up does so on its own
expect_lit "HEADLESS-1" "one powered-off monitor returns"
"$UMBRIEL" msg dpms-on headless-2 > /dev/null
expect_lit "$both" "named dpms-on after the return"

# Woken while disconnected.
"$UMBRIEL" msg dpms-off HEADLESS-2 > /dev/null
unplug HEADLESS-2
"$UMBRIEL" msg dpms-on > /dev/null
plug HEADLESS-2
expect_lit "$both" "dpms-on while disconnected"

echo "a powered-off monitor that reconnects stays off until input or dpms-on"
