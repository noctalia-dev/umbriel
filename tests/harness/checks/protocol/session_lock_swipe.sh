#!/usr/bin/env bash
# A swipe forwarded to a client ends, cancelled, when the session locks: the fingers lift behind the lock, where the
# client no longer has pointer focus and would never hear of it.
set -euo pipefail
source "$UMBRIEL_HARNESS_LIB"

readonly LOG="$UMBRIEL_RUNTIME_DIR/window.log"
readonly LOCK_LOG="$UMBRIEL_RUNTIME_DIR/lock-client.log"
readonly LOCK_FIFO="$UMBRIEL_RUNTIME_DIR/lock-control"

await_line() {
  for _ in $(seq 100); do
    grep -q "$2" "$1" && return 0
    sleep 0.05
  done
  echo "expected '$2' in: $(cat "$1")"
  exit 1
}

LOG_SWIPES=1 "$UMBRIEL_SEAT_LOG_CLIENT" swiped > "$LOG" 2>&1 &
for _ in $(seq 100); do
  read -r x y < <("$UMBRIEL" windows --json | jq -r '.[] | "\(.x + .w / 2 | floor) \(.y + .h / 2 | floor)"') && break
  sleep 0.05
done
"$UMBRIEL" settle > /dev/null
pointer_hold 1280 720 move "$x" "$y" --
await_line "$LOG" '^pointer-enter$'

"$UMBRIEL" swipe-test begin 0 5 > /dev/null
await_line "$LOG" '^swipe-begin fingers=5$'
if grep -q '^swipe-end' "$LOG"; then
  echo "the swipe ended before the session locked: $(cat "$LOG")"
  exit 1
fi

mkfifo "$LOCK_FIFO"
exec {lock_fd}<> "$LOCK_FIFO"
"$UMBRIEL_LOCK_CLIENT" <&"$lock_fd" > "$LOCK_LOG" 2>&1 &
await_line "$LOCK_LOG" '^locked$'
await_line "$LOG" '^swipe-end cancelled=1$'

# The rest of the swipe belongs to nobody.
"$UMBRIEL" swipe-test update 10 40 0 > /dev/null
"$UMBRIEL" swipe-test end 20 0 > /dev/null
echo unlock >&"$lock_fd"
await_line "$LOCK_LOG" '^unlocked$'
if (($(grep -c '^swipe-' "$LOG") != 2)); then
  echo "the client got more of the swipe after its end: $(cat "$LOG")"
  exit 1
fi
echo "locking the session ended the client's swipe"
