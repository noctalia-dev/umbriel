#!/usr/bin/env bash
# A swipe forwarded to a client ends, cancelled, when the pointer focus leaves that client or a screenshot selection
# takes the input. No other client hears the rest of a swipe it never saw begin.
set -euo pipefail
source "$UMBRIEL_HARNESS_LIB"

readonly FIRST_LOG="$UMBRIEL_RUNTIME_DIR/first.log"
readonly SECOND_LOG="$UMBRIEL_RUNTIME_DIR/second.log"

await_line() {
  for _ in $(seq 100); do
    grep -q "$2" "$1" && return 0
    sleep 0.05
  done
  echo "expected '$2' in: $(cat "$1")"
  exit 1
}

expect_swipes() {
  local count
  count=$(grep -c '^swipe-' "$1" || true)
  if ((count != $2)); then
    echo "expected $2 swipe events $3: $(cat "$1")"
    exit 1
  fi
}

center() {
  "$UMBRIEL" windows --json | jq -r --arg title "$1" '
    .[] | select(.title == $title) | "\(.x + .w / 2 | floor) \(.y + .h / 2 | floor)"'
}

LOG_SWIPES=1 "$UMBRIEL_SEAT_LOG_CLIENT" first > "$FIRST_LOG" 2>&1 &
LOG_SWIPES=1 "$UMBRIEL_SEAT_LOG_CLIENT" second > "$SECOND_LOG" 2>&1 &
for _ in $(seq 100); do
  [[ -n $(center first) && -n $(center second) ]] && break
  sleep 0.05
done
"$UMBRIEL" settle > /dev/null
read -r first_x first_y < <(center first)
read -r second_x second_y < <(center second)

pointer_hold 1280 720 move "$first_x" "$first_y" -- move "$second_x" "$second_y"
await_line "$FIRST_LOG" '^pointer-enter$'
"$UMBRIEL" swipe-test begin 0 5 > /dev/null
await_line "$FIRST_LOG" '^swipe-begin fingers=5$'
# A client is not told the finger count of an update, so the command reports what it sent.
fingers=$("$UMBRIEL" swipe-test update 5 40 0 --json | jq .fingers)
[[ $fingers == 5 ]] || { echo "a swipe begun with 5 fingers went on with $fingers"; exit 1; }
await_line "$FIRST_LOG" '^swipe-update$'

pointer_release
await_line "$SECOND_LOG" '^pointer-enter$'
await_line "$FIRST_LOG" '^swipe-end cancelled=1$'
"$UMBRIEL" swipe-test update 10 40 0 > /dev/null
"$UMBRIEL" swipe-test end 20 0 > /dev/null

# The next swipe is the second window's own, so its events also order everything before it.
"$UMBRIEL" swipe-test begin 30 5 > /dev/null
await_line "$SECOND_LOG" '^swipe-begin fingers=5$'
expect_swipes "$FIRST_LOG" 3 "in the window the pointer left"
expect_swipes "$SECOND_LOG" 1 "in the window the pointer entered"

"$UMBRIEL" msg screenshot-region --pipe "cat > /dev/null" > /dev/null
await_line "$SECOND_LOG" '^swipe-end cancelled=1$'
"$UMBRIEL" swipe-test update 40 40 0 > /dev/null
"$UMBRIEL" swipe-test end 50 0 > /dev/null
"$UMBRIEL_POINTER_CLIENT" 1280 720 tap 1 > /dev/null

"$UMBRIEL" swipe-test begin 60 5 > /dev/null
"$UMBRIEL" swipe-test end 70 0 > /dev/null
await_line "$SECOND_LOG" '^swipe-end cancelled=0$'
expect_swipes "$SECOND_LOG" 4 "after the selection"
echo "a swipe stays with the client that saw it begin, and always ends there"
