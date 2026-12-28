#!/usr/bin/env bash
# A burst of pointer motion reuses the scene hit test from one event to the next while nothing changes the scene.
# Crossing between windows inside the burst must still move sloppy focus and pointer focus with every crossing, and
# deliver the motion each window sees at its own coordinates.
set -euo pipefail

readonly OUTPUT_W=1280
readonly OUTPUT_H=720
readonly POINTER="${UMBRIEL_POINTER_CLIENT:-./build-debug/tests/pointer-client}"
readonly SEAT_LOG="${UMBRIEL_SEAT_LOG_CLIENT:-./build-debug/tests/seat-log-client}"

windows() { "$UMBRIEL" windows --json; }
window() { windows | jq -c --arg title "$1" '.[] | select(.title == $title)'; }
field() { window "$1" | jq -r ".$2"; }
pointer() { "$POINTER" "$OUTPUT_W" "$OUTPUT_H" "$@"; }
log_of() { echo "$UMBRIEL_RUNTIME_DIR/$1.log"; }
events() { grep -c "^$2$" "$(log_of "$1")" || true; }

spawn() {
  LOG_POINTER_INPUT=1 "$SEAT_LOG" "$1" > "$(log_of "$1")" 2>&1 &
  for _ in $(seq 60); do
    [[ -n $(window "$1") ]] && return 0
    sleep 0.1
  done
  echo "window $1 did not map: $(windows)"
  exit 1
}

active_title() { windows | jq -r '[.[] | select(.active) | .title] | if length == 1 then .[0] else "none" end'; }

wait_for_active() {
  for _ in $(seq 60); do
    [[ $(active_title) == "$1" ]] && return 0
    sleep 0.05
  done
  echo "expected '$1' to be active: $(windows)"
  exit 1
}

wait_for_events() {
  local title=$1 event=$2 want=$3
  for _ in $(seq 60); do
    (($(events "$title" "$event") >= want)) && return 0
    sleep 0.05
  done
  echo "expected $want '$event' in $title, saw $(events "$title" "$event"): $(cat "$(log_of "$title")")"
  exit 1
}

# The last motion a window received must be the layout point (x, y) in its own coordinates.
expect_last_motion() {
  local title=$1 x=$2 y=$3 context=$4 got_x got_y want_x want_y
  read -r got_x got_y <<< "$(sed -n 's/^pointer-motion x=\([-0-9.]*\) y=\([-0-9.]*\)$/\1 \2/p' "$(log_of "$title")" | tail -1)"
  want_x=$((x - $(field "$title" x)))
  want_y=$((y - $(field "$title" y)))
  # Whole layout points stay whole in the window, and the client logs them with three decimals.
  if [[ $got_x != "$want_x.000" || $got_y != "$want_y.000" ]]; then
    echo "$context: expected $title to see the pointer at $want_x,$want_y, last motion was '${got_x:-none} ${got_y:-}'"
    exit 1
  fi
}

cat >> "$UMBRIEL_CONFIG" <<'EOF'

[layout]
mode = "scrolling"

[layout.scrolling]
default_extent_fraction = 0.5

[animation]
duration_ms = 1
curve = "linear"

[input.focus]
follows_mouse = "sloppy"
EOF
"$UMBRIEL" msg config-reload > /dev/null

spawn burst-left
spawn burst-right
"$UMBRIEL" settle

left_x=$(field burst-left x)
right_x=$(field burst-right x)
y=$(($(field burst-left y) + 100))
((right_x > left_x + 200)) || {
  echo "expected two side by side columns: $(windows)"
  exit 1
}

# The right window opened last and holds keyboard focus; both logs already show their opening focus changes.
right_enters_before=$(events burst-right 'keyboard-enter.*')
left_enters_before=$(events burst-left 'keyboard-enter.*')

# One burst: inside the left window, across into the right one, and back, without a roundtrip to settle in between.
burst=()
for step in $(seq 0 9); do burst+=(move $((left_x + 40 + step)) "$y"); done
for step in $(seq 0 9); do burst+=(move $((right_x + 40 + step)) "$y"); done
for step in $(seq 0 9); do burst+=(move $((left_x + 60 + step)) "$y"); done
pointer "${burst[@]}"
wait_for_active burst-left
wait_for_events burst-right pointer-enter 1
wait_for_events burst-right pointer-leave 1
wait_for_events burst-left pointer-enter 2
expect_last_motion burst-left $((left_x + 69)) "$y" "after the burst"
expect_last_motion burst-right $((right_x + 49)) "$y" "inside the burst"

# Each crossing moved keyboard focus on its own, not merged into the return: the first motion and the return focus
# the left window, the crossing in between the right one.
wait_for_events burst-right 'keyboard-enter.*' $((right_enters_before + 1))
wait_for_events burst-left 'keyboard-enter.*' $((left_enters_before + 2))

echo "a motion burst kept focus and pointer contents exact across every crossing"
