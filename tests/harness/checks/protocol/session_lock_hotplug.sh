#!/usr/bin/env bash
# harness: outputs=2
# Monitors go away and come back behind the lock, at every point of its life: waiting for its surfaces, waiting for its
# frames, held, and left behind by a crashed client. No monitor shows the session meanwhile, a lock that waited for a
# monitor now gone completes without it, and unlocking gives the keyboard to the window that had it, or to the one on
# the monitor that is left.
set -euo pipefail
source "$UMBRIEL_HARNESS_LIB"

cat >> "$UMBRIEL_CONFIG" <<'CONFIG'
[animation]
enabled = false
[colors]
backdrop = "#000000FF"
[output.HEADLESS-1]
position = [0, 0]
[output.HEADLESS-2]
position = [1280, 0]
[[window_rule]]
match.title = "^stay$"
default_output = "HEADLESS-1"
[[window_rule]]
match.title = "^away$"
default_output = "HEADLESS-2"
CONFIG
"$UMBRIEL" msg config-reload > /dev/null

# Both windows are red, which neither the lock surface nor the blank behind it contains.
for title in stay away; do
  FOLLOW_CONFIGURES=1 FILL_COLOR=0xFFFF0000 "$UMBRIEL_UNMAP_CLIENT" "$title" 600 400 > "$UMBRIEL_RUNTIME_DIR/$title.log" 2>&1 &
  await_window "$title"
done
"$UMBRIEL" settle > /dev/null

outputs() { "$UMBRIEL" outputs --json | jq -r '.[].name'; }
count() { # $1 output, $2 predicate
  grim -o "$1" "$UMBRIEL_RUNTIME_DIR/$1.png"
  "$UMBRIEL_PIXEL_PROBE" "$UMBRIEL_RUNTIME_DIR/$1.png" count "$2"
}
readonly SESSION='r > 0.2' LOCK='r > 0.05 && r < 0.08 && g > 0.11 && g < 0.14 && b > 0.17 && b < 0.2'

# Every monitor there is shows no pixel of the session. $2 names the ones a lock surface covers; the rest are blank.
expect_hidden() {
  local output leaked covered
  for output in $(outputs); do
    leaked=$(count "$output" "$SESSION")
    ((leaked == 0)) || { echo "$1: $output shows $leaked pixels of the session"; exit 1; }
    covered=$(count "$output" "$LOCK")
    if [[ " $2 " == *" $output "* ]]; then
      ((covered == 1280 * 720)) || { echo "$1: the lock surface covers $covered pixels of $output"; exit 1; }
    else
      ((covered == 0)) || { echo "$1: $output shows a lock surface it does not have"; exit 1; }
    fi
  done
  if "$UMBRIEL" windows --json | jq -e 'any(.[]; .active)' > /dev/null; then
    echo "$1: a window is active behind the lock: $("$UMBRIEL" windows --json)"
    exit 1
  fi
}

# The session is back and typing reaches window $2 alone.
expect_session() {
  local other=stay active output reached untouched
  [[ $2 == stay ]] && other=away
  "$UMBRIEL" settle > /dev/null
  for output in $(outputs); do
    (($(count "$output" "$SESSION") > 100000)) || { echo "$1: $output did not get its session back"; exit 1; }
  done
  active=$("$UMBRIEL" windows --json | jq -r '[.[] | select(.active) | .title] | join(",")')
  [[ $active == "$2" ]] || { echo "$1: '$active' is active, expected '$2'"; exit 1; }
  reached=$(events "$UMBRIEL_RUNTIME_DIR/$2.log" 'key 30 1')
  untouched=$(events "$UMBRIEL_RUNTIME_DIR/$other.log" 'key 30 1')
  "$UMBRIEL_POINTER_CLIENT" 1 1 keyboard-only tap 30
  await_lines "$UMBRIEL_RUNTIME_DIR/$2.log" 'key 30 1' $((reached + 1))
  [[ $(events "$UMBRIEL_RUNTIME_DIR/$other.log" 'key 30 1') == "$untouched" ]] \
    || { echo "$1: '$other' heard the key typed into '$2'"; exit 1; }
}

unplug() { "$UMBRIEL" output-destroy "$1" > /dev/null; }
plug() { "$UMBRIEL" output-create "$@" > /dev/null; }
focus() {
  "$UMBRIEL" msg window-focus "$(window_by_title "$1" | jq -r .id)" > /dev/null
  [[ $(window_by_title "$1" | jq .active) == true ]]
}

# One lock client at a time, commanded through LOCK_FD and logging to LOCK_LOG.
locks=0
start_lock() {
  locks=$((locks + 1))
  LOCK_LOG=$UMBRIEL_RUNTIME_DIR/lock-$locks.log
  mkfifo "$UMBRIEL_RUNTIME_DIR/lock-$locks"
  exec {LOCK_FD}<> "$UMBRIEL_RUNTIME_DIR/lock-$locks"
  "$UMBRIEL_LOCK_CLIENT" "$@" <&"$LOCK_FD" > "$LOCK_LOG" 2>&1 &
  LOCK_PID=$!
}
unlock() {
  echo unlock >&"$LOCK_FD"
  await_lines "$LOCK_LOG" 'unlocked$' 1
  wait "$LOCK_PID"
  exec {LOCK_FD}>&-
}
crash_lock() {
  kill -KILL "$LOCK_PID"
  wait "$LOCK_PID" 2> /dev/null || true
  exec {LOCK_FD}>&-
}

# The monitor with the keyboard goes for good: its window moves over and the one already there gets the keyboard.
focus away
start_lock
await_lines "$LOCK_LOG" 'locked$' 1
expect_hidden "locked" "HEADLESS-1 HEADLESS-2"
unplug HEADLESS-2
expect_hidden "unplugged behind the lock" "HEADLESS-1"
unlock
expect_session "unlocked on the monitor left" stay

# It is plugged in behind the next lock, which has no surface for it and never covered that part of the layout.
start_lock
await_lines "$LOCK_LOG" 'locked$' 1
plug HEADLESS-2
expect_hidden "plugged in behind the lock" "HEADLESS-1"
unlock
expect_session "unlocked with another monitor" stay
[[ $(window_by_title away | jq -r .output) == HEADLESS-2 ]]

# Gone and back behind one lock, it brings its window and the keyboard home.
focus away
start_lock
await_lines "$LOCK_LOG" 'locked$' 1
unplug HEADLESS-2
plug HEADLESS-2
expect_hidden "replugged behind the lock" "HEADLESS-1"
unlock
expect_session "unlocked with the monitor back" away

# A pending lock waits for a surface on the second monitor. Without that monitor it has everything it needs.
start_lock --defer-commit
await_lines "$LOCK_LOG" 'configured$' 1
echo commit-first >&"$LOCK_FD"
await_lines "$LOCK_LOG" 'committed-first$' 1
unplug HEADLESS-2
await_lines "$LOCK_LOG" 'locked$' 1
if grep -q 'lock surfaces were not ready' "$UMBRIEL_LOG"; then
  echo "the pending lock ran into its deadline instead of completing without the unplugged monitor"
  exit 1
fi
expect_hidden "locked without the monitor it waited for" "HEADLESS-1"
unlock
expect_session "unlocked after a pending unplug" stay

# Every surface is ready but one monitor, drawing a frame every ten seconds, has not shown the lock yet.
plug HEADLESS-2 1280x720@0.1
start_lock
for _ in {1..100}; do
  (($(count HEADLESS-1 "$LOCK") == 1280 * 720)) && break
  sleep 0.05
done
! grep -q '^locked$' "$LOCK_LOG" || { echo "the lock did not wait for the slow monitor"; exit 1; }
unplug HEADLESS-2
await_lines "$LOCK_LOG" 'locked$' 1
expect_hidden "locked without the monitor it waited to present" "HEADLESS-1"
unlock
expect_session "unlocked after a presenting unplug" stay

# A pending client crashes after the unplug: nothing was hidden yet, and the desktop goes on taking focus.
plug HEADLESS-2
"$UMBRIEL" settle > /dev/null
focus away
start_lock --defer-commit
await_lines "$LOCK_LOG" 'configured$' 1
unplug HEADLESS-2
crash_lock
await_lines "$UMBRIEL_LOG" '.*client destroyed before lock confirmation' 1
focus stay
expect_session "abandoned before it locked" stay

# The client crashes while it holds the lock. The blank it leaves covers every monitor, also after all of them went.
plug HEADLESS-2
"$UMBRIEL" settle > /dev/null
focus away
start_lock
await_lines "$LOCK_LOG" 'locked$' 1
crash_lock
await_lines "$UMBRIEL_LOG" '.*client destroyed while locked' 1
unplug HEADLESS-2
expect_hidden "unplugged after the crash" ""
unplug HEADLESS-1
plug HEADLESS-1
plug HEADLESS-2
expect_hidden "all monitors replugged after the crash" ""
start_lock
await_lines "$LOCK_LOG" 'locked$' 1
expect_hidden "locked again" "HEADLESS-1 HEADLESS-2"
unlock
expect_session "unlocked by the replacement" away
echo "$locks locks hid the session through every unplug and gave the keyboard back"
