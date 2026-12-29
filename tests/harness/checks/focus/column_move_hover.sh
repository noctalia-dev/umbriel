#!/usr/bin/env bash
# Moving the focused column away can swap an unfocused column beneath a stationary pointer. The swapped column must hear
# of the pointer on the next frame without any motion, and motion inside it must refresh hover focus without requiring
# a border crossing.
set -euo pipefail

readonly OUTPUT_W=1280
readonly OUTPUT_H=720
readonly POINTER="${UMBRIEL_POINTER_CLIENT:-./build-debug/tests/pointer-client}"
readonly CLIENT="${UMBRIEL_UNMAP_CLIENT:-./build-debug/tests/unmap-client}"
readonly SEAT_LOG="${UMBRIEL_SEAT_LOG_CLIENT:-./build-debug/tests/seat-log-client}"
readonly RIGHT_LOG="$UMBRIEL_RUNTIME_DIR/scene-move-right.log"

spawn_client() { "$CLIENT" "$1" 1200 700 > /dev/null 2>&1 & }
pointer_enters() { grep -c '^pointer-enter$' "$RIGHT_LOG" || true; }

wait_for_count() {
  local want=$1
  for _ in $(seq 60); do
    [[ $("$UMBRIEL" windows --json | jq 'length') -eq $want ]] && return 0
    sleep 0.05
  done
  echo "expected $want windows, got: $("$UMBRIEL" windows --json)"
  return 1
}

wait_for_active() {
  local want=$1
  for _ in $(seq 60); do
    [[ $("$UMBRIEL" windows --json | jq -r '[.[] | select(.active) | .title] | if length == 1 then .[0] else "none" end') == "$want" ]] && return 0
    sleep 0.05
  done
  echo "expected '$want' to be active: $("$UMBRIEL" windows --json)"
  return 1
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

spawn_client scene-move-left
wait_for_count 1
LOG_POINTER_INPUT=1 "$SEAT_LOG" scene-move-right > "$RIGHT_LOG" 2>&1 &
wait_for_count 2
sleep 0.1

left_x=$("$UMBRIEL" windows --json | jq -r '.[] | select(.title == "scene-move-left") | .x')
pointer_x=$((left_x + 50))
"$POINTER" "$OUTPUT_W" "$OUTPUT_H" move "$pointer_x" 360
wait_for_active scene-move-left

enters_before=$(pointer_enters)
"$UMBRIEL" msg column-move-right > /dev/null
sleep 0.1
wait_for_active scene-move-left
for _ in $(seq 60); do
  (($(pointer_enters) > enters_before)) && break
  sleep 0.05
done
if (($(pointer_enters) <= enters_before)); then
  echo "expected scene-move-right to get pointer focus without motion after the move: $(cat "$RIGHT_LOG")"
  exit 1
fi

"$POINTER" "$OUTPUT_W" "$OUTPUT_H" move "$((pointer_x + 1))" 360
wait_for_active scene-move-right

echo "motion refreshed hover focus after a column move swapped another column beneath the pointer"
