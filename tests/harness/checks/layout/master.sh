#!/usr/bin/env bash
# Real clients exercise master count changes, directional and cyclic focus order, and swap ordering through compositor seams.
set -euo pipefail

spawn_client() {
  foot --title="harness-master-$1" sh -c 'sleep 120' > /dev/null 2>&1 &
}

wait_for_windows() {
  local want=$1
  for _ in $(seq 40); do
    if [[ $("$UMBRIEL" windows --json | jq 'length') -eq $want ]]; then
      return 0
    fi
    sleep 0.25
  done
  echo "timed out waiting for $want window(s), saw: $("$UMBRIEL" windows --json)"
  return 1
}

wait_for_query() {
  local query=$1
  local message=$2
  for _ in $(seq 40); do
    if "$UMBRIEL" windows --json | jq -e "$query" > /dev/null; then
      return 0
    fi
    sleep 0.1
  done
  echo "$message: $("$UMBRIEL" windows --json)"
  return 1
}

cat >> "$UMBRIEL_CONFIG" <<'EOF'

[layout]
mode = "master"

[animation]
duration_ms = 1
curve = "linear"

[[window_rule]]
match.title = "^harness-master-float"
default_floating = true
default_position = { x = 500, y = 450, anchor = "top_left" }
EOF
"$UMBRIEL" msg config-reload > /dev/null

# The 1280x720 headless output uses edgePad 10 and totalGap 12. Content is 1260x700. With the default 0.55 master
# fraction, the divisible width is 1248: master round(0.55 * 1248) = 686, stack = 562. Two rows share
# 700 - 12 = 688 pixels, so each is 344 pixels high.
spawn_client a
wait_for_windows 1

spawn_client b
wait_for_windows 2

spawn_client c
wait_for_windows 3

# Focus memory: leaving the stack and coming back lands on the row that was focused last.
"$UMBRIEL" msg window-focus-left > /dev/null
wait_for_query \
  'any(.[]; .title == "harness-master-a" and .focused == true)' \
  "focus-left did not reach master"
"$UMBRIEL" msg window-focus-right > /dev/null
wait_for_query \
  'any(.[]; .title == "harness-master-c" and .focused == true)' \
  "focus-right did not land on the stack top first"
"$UMBRIEL" msg window-focus-down > /dev/null
wait_for_query \
  'any(.[]; .title == "harness-master-b" and .focused == true)' \
  "focus-down did not reach the lower stack row"
"$UMBRIEL" msg window-focus-left > /dev/null
wait_for_query \
  'any(.[]; .title == "harness-master-a" and .focused == true)' \
  "focus-left did not return to master"
"$UMBRIEL" msg window-focus-right > /dev/null
wait_for_query \
  'any(.[]; .title == "harness-master-b" and .focused == true)' \
  "focus-right did not return to the last-focused stack row"
"$UMBRIEL" msg window-focus-up > /dev/null
wait_for_query \
  'any(.[]; .title == "harness-master-c" and .focused == true)' \
  "focus-up did not restore c for the consume step"

# consume-left pulls c into the master column so the count actions have two master rows to move.
"$UMBRIEL" msg window-consume-left > /dev/null

"$UMBRIEL" msg window-focus-right > /dev/null
wait_for_query \
  'any(.[]; .title == "harness-master-b" and .focused == true)' \
  "focus-right did not cross from master to stack"

"$UMBRIEL" msg window-focus-left > /dev/null
wait_for_query \
  'any(.[]; .title == "harness-master-c" and .focused == true)' \
  "focus-left did not cross back to the master column's last-focused row"

"$UMBRIEL" msg layout-master-count-decrease > /dev/null
wait_for_query \
  'any(.[]; .title == "harness-master-a" and .x == 10 and .y == 10 and .w == 686 and .h == 700) and any(.[]; .title == "harness-master-c" and .x == 708 and .y == 10 and .w == 562 and .h == 344) and any(.[]; .title == "harness-master-b" and .x == 708 and .y == 366 and .w == 562 and .h == 344)' \
  "layout-master-count-decrease did not demote the last master window to the stack top"

"$UMBRIEL" msg layout-master-count-increase > /dev/null
wait_for_query \
  'any(.[]; .title == "harness-master-a" and .x == 10 and .y == 10 and .w == 686 and .h == 344) and any(.[]; .title == "harness-master-c" and .x == 10 and .y == 366 and .w == 686 and .h == 344) and any(.[]; .title == "harness-master-b" and .x == 708 and .y == 10 and .w == 562 and .h == 700)' \
  "layout-master-count-increase did not promote the stack top to the master bottom"

# Cycling below starts from the master top row.
"$UMBRIEL" msg window-focus-up > /dev/null
wait_for_query \
  'any(.[]; .title == "harness-master-a" and .focused == true)' \
  "focus-up did not reach the master top row"

"$UMBRIEL" msg window-focus-next > /dev/null
wait_for_query \
  'any(.[]; .title == "harness-master-c" and .focused == true)' \
  "window-focus-next did not focus c after a"
"$UMBRIEL" msg window-focus-next > /dev/null
wait_for_query \
  'any(.[]; .title == "harness-master-b" and .focused == true)' \
  "window-focus-next did not focus b after c"
"$UMBRIEL" msg window-focus-next > /dev/null
wait_for_query \
  'any(.[]; .title == "harness-master-a" and .focused == true)' \
  "window-focus-next did not wrap from b to a"
"$UMBRIEL" msg window-focus-previous > /dev/null
wait_for_query \
  'any(.[]; .title == "harness-master-b" and .focused == true)' \
  "window-focus-previous did not wrap from a to b"
"$UMBRIEL" msg window-focus-next > /dev/null
wait_for_query \
  'any(.[]; .title == "harness-master-a" and .focused == true)' \
  "window-focus-next did not return focus from b to a"

"$UMBRIEL" msg window-swap-next > /dev/null
wait_for_query \
  'any(.[]; .title == "harness-master-c" and .x == 10 and .y == 10 and .w == 686 and .h == 344) and any(.[]; .title == "harness-master-a" and .x == 10 and .y == 366 and .w == 686 and .h == 344 and .focused == true) and any(.[]; .title == "harness-master-b" and .x == 708 and .y == 10 and .w == 562 and .h == 700)' \
  "window-swap-next did not exchange master rows while retaining focus"

# A float between the master and stack wins the rightward step. Past the stack, it loses to the usual tile.
"$UMBRIEL_UNMAP_CLIENT" harness-master-float 120 100 > /dev/null 2>&1 &
wait_for_windows 4
"$UMBRIEL" settle
master_id=$("$UMBRIEL" windows --json | jq -r '.[] | select(.title == "harness-master-a") | .id')
"$UMBRIEL" msg window-focus "$master_id" > /dev/null
"$UMBRIEL" msg window-focus-right > /dev/null
wait_for_query 'any(.[]; .title == "harness-master-float" and .focused)' "nearer float lost to the stack"
"$UMBRIEL" msg window-move-to top_right 0 450 > /dev/null
"$UMBRIEL" settle
"$UMBRIEL" msg window-focus "$master_id" > /dev/null
"$UMBRIEL" msg window-focus-right > /dev/null
wait_for_query 'any(.[]; .title == "harness-master-b" and .focused)' "nearer stack lost to the float"

# Two floats close together on the vertical axis take priority over the stack. Minimizing one removes it from navigation.
"$UMBRIEL_UNMAP_CLIENT" harness-master-float-lower 120 100 > /dev/null 2>&1 &
wait_for_windows 5
"$UMBRIEL" msg window-move-to top_right 0 480 > /dev/null
"$UMBRIEL" settle
"$UMBRIEL" msg window-focus-up > /dev/null
wait_for_query 'any(.[]; .title == "harness-master-float" and .focused)' "focus-up skipped the nearer float"
"$UMBRIEL" msg window-focus-down > /dev/null
wait_for_query 'any(.[]; .title == "harness-master-float-lower" and .focused)' "focus-down skipped the nearer float"
"$UMBRIEL" msg window-minimize > /dev/null
float_id=$("$UMBRIEL" windows --json | jq -r '.[] | select(.title == "harness-master-float") | .id')
"$UMBRIEL" msg window-focus "$float_id" > /dev/null
"$UMBRIEL" msg window-focus-down > /dev/null
wait_for_query 'any(.[]; .title == "harness-master-a" and .focused)' "minimized float blocked the diagonal tile"

echo "master count, focus memory, focus order, and swap ordering hold with real clients"
