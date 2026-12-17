#!/usr/bin/env bash
# A client pointer lock belongs to the keyboard-focused window. Hovering a game
# while another window holds the keyboard must not activate its lock; moving
# the keyboard away releases it, and returning activates it again.
set -euo pipefail
source "$UMBRIEL_HARNESS_LIB"

readonly SEAT_LOG="${UMBRIEL_SEAT_LOG_CLIENT:-./build-debug/tests/seat-log-client}"
readonly POINTER="${UMBRIEL_POINTER_CLIENT:-./build-debug/tests/pointer-client}"
readonly GAME=constraint-focus-game
readonly OTHER=constraint-focus-other
readonly LOG="$UMBRIEL_RUNTIME_DIR/$GAME.log"

windows() { "$UMBRIEL" windows --json; }
window() { windows | jq -c --arg title "$1" '.[] | select(.title == $title)'; }
log_events() { grep -c "^$1" "$LOG" 2>/dev/null || true; }

wait_windows() {
  local want=$1
  for _ in $(seq 100); do
    [[ $(windows | jq length) == "$want" ]] && return 0
    sleep 0.025
  done
  echo "windows did not reach $want: $(windows)"
  exit 1
}

wait_active() {
  local title=$1
  for _ in $(seq 100); do
    [[ $(window "$title" | jq -r '.active') == true ]] && return 0
    sleep 0.025
  done
  echo "$title never became active: $(windows)"
  exit 1
}

cat >> "$UMBRIEL_CONFIG" <<'CONFIG'

[animation]
enabled = false

[input.focus]
follows_mouse = "sloppy"
CONFIG
"$UMBRIEL" msg config-reload > /dev/null

mkfifo "$UMBRIEL_RUNTIME_DIR/$GAME.fifo"
exec {GAME_FD}<>"$UMBRIEL_RUNTIME_DIR/$GAME.fifo"
POINTER_CONSTRAINT_CONTROL=1 "$SEAT_LOG" "$GAME" <&"$GAME_FD" > "$LOG" 2>&1 &
"$SEAT_LOG" "$OTHER" > "$UMBRIEL_RUNTIME_DIR/$OTHER.log" 2>&1 &
wait_windows 2

read -r gx gy gw gh < <(window "$GAME" | jq -r '"\(.x) \(.y) \(.w) \(.h)"')
cx=$((gx + gw / 2)); cy=$((gy + gh / 2))
pointer() { "$POINTER" 1280 720 "$@"; }

control() {
  local command=$1 n
  n=$(log_events "constraint-command $command")
  printf '%s' "$command" >&"$GAME_FD"
  for _ in $(seq 200); do
    [[ $(log_events "constraint-command $command") -gt $n ]] && return 0
    sleep 0.025
  done
  echo "the client never acknowledged '$command': $(tail -5 "$LOG")"
  return 1
}

# Put the game under the pointer and give it the keyboard. A lock requested now
# activates, so the later focus transitions have a lock to release and retake.
"$UMBRIEL" msg window-focus "$(window "$GAME" | jq -r .id)" > /dev/null
wait_active "$GAME"
pointer move "$cx" "$cy"
"$UMBRIEL" settle
[[ $(log_events pointer-enter) -ge 1 ]] || { echo "the game never received pointer-enter"; exit 1; }
control l
await_events "$LOG" pointer-locked 1

# Keyboard focus away releases the lock even though the pointer stays on the game.
"$UMBRIEL" msg window-focus "$(window "$OTHER" | jq -r .id)" > /dev/null
wait_active "$OTHER"
await_events "$LOG" pointer-unlocked 1

# Motion over the game without keyboard focus must not refocus it or activate a
# new lock request. The request roundtrip delivers any activation before the
# client logs the command, so the count is final when control() returns.
pointer relative 1 0
"$UMBRIEL" settle
wait_active "$OTHER"
control l
[[ $(log_events pointer-locked) -eq 1 ]] || { echo "a lock activated while another window held the keyboard: $(tail -10 "$LOG")"; exit 1; }

# Focus returning activates the pending lock, and the next focus change releases it.
"$UMBRIEL" msg window-focus "$(window "$GAME" | jq -r .id)" > /dev/null
await_events "$LOG" pointer-locked 2
"$UMBRIEL" msg window-focus "$(window "$OTHER" | jq -r .id)" > /dev/null
await_events "$LOG" pointer-unlocked 2

# A second return reactivates the same persistent lock.
"$UMBRIEL" msg window-focus "$(window "$GAME" | jq -r .id)" > /dev/null
await_events "$LOG" pointer-locked 3
control u

echo "client pointer locks follow keyboard focus across hover and refocus"
