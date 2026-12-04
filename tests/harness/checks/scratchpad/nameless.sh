#!/usr/bin/env bash
# harness: outputs=2
# A scratchpad action with no name takes the pad the keyboard is in, the pad visible on the invoking
# output, or the only pad defined. With nothing to infer from, the action is rejected as it was before.
set -euo pipefail

readonly CLIENT="${UMBRIEL_FRACTIONAL_CLIENT:-./build-debug/tests/fractional-client}"
readonly POINTER="${UMBRIEL_POINTER_CLIENT:-./build-debug/tests/pointer-client}"
readonly BASELINE="$(< "$UMBRIEL_CONFIG")"
readonly PLAIN=nameless-plain
readonly TERM_A=nameless-term-a

write_config() {
  {
    printf '%s\n' "$BASELINE"
    printf '%s\n' "$1"
  } > "$UMBRIEL_CONFIG"
}

windows() { "$UMBRIEL" windows --json; }

field_of() {
  windows | jq -r --arg title "$1" --arg field "$2" '.[] | select(.title == $title) | .[$field]'
}

wait_for_count() {
  local expected=$1 count=
  for _ in $(seq 80); do
    count=$(windows | jq 'length')
    [[ $count == "$expected" ]] && return 0
    sleep 0.1
  done
  echo "expected $expected windows, got $count: $(windows)"
  return 1
}

wait_for_field() {
  local title=$1 field=$2 expected=$3 actual=
  for _ in $(seq 80); do
    actual=$(field_of "$title" "$field")
    [[ $actual == "$expected" ]] && return 0
    sleep 0.1
  done
  echo "expected '$title' field '$field' to be '$expected', got '$actual': $(windows)"
  return 1
}

focus_window() {
  local id=
  id=$(field_of "$1" id)
  "$UMBRIEL" msg window-focus "$id" > /dev/null
}

expect_rejected() {
  local action=$1 expected=$2 output=
  if output=$("$UMBRIEL" msg $action 2>&1); then
    echo "expected '$action' to be rejected with '$expected'"
    return 1
  fi
  if [[ $output != *"$expected"* ]]; then
    echo "expected '$action' to mention '$expected', got: $output"
    return 1
  fi
}

spawn() {
  local title=$1 expected=
  expected=$(( $(windows | jq 'length') + 1 ))
  "$CLIENT" "$title" > "$UMBRIEL_RUNTIME_DIR/$title.log" 2>&1 &
  wait_for_count "$expected"
}

readonly COMMON_CONFIG='
[animation]
enabled = false

[animation.scratchpad]
dim = 0.0
blur = false

[output.HEADLESS-1]
mode = "1280x720"
position = [0, 0]
workspaces = ["LEFT"]

[output.HEADLESS-2]
mode = "1280x720"
position = [1280, 0]
workspaces = ["RIGHT"]

[[window_rule]]
match.title = "^nameless-"
default_output = "HEADLESS-1"
default_floating = true
default_floating_size_px = { width = 360, height = 220 }
default_position = { x = 240, y = 180, anchor = "top_left" }
'

# The implicit default is the only pad, so a nameless action uses it.
write_config "$COMMON_CONFIG"
"$UMBRIEL" msg config-reload > /dev/null
"$POINTER" 2560 720 move 640 360

spawn "$PLAIN"
focus_window "$PLAIN"
"$UMBRIEL" msg window-move-to-scratchpad > /dev/null
wait_for_field "$PLAIN" scratchpad default
"$UMBRIEL" msg scratchpad-toggle > /dev/null
wait_for_field "$PLAIN" active true
"$UMBRIEL" msg scratchpad-toggle > /dev/null

# Two pads, none visible, and the keyboard on a workspace window: nothing to infer from.
write_config "$COMMON_CONFIG

[[scratchpad]]
name = \"term\"
modal = false

[[scratchpad]]
name = \"music\"
modal = false"
"$UMBRIEL" msg config-reload > /dev/null
wait_for_field "$PLAIN" scratchpad ""
focus_window "$PLAIN"
expect_rejected scratchpad-toggle "scratchpad name required"
expect_rejected scratchpad-window-cycle "scratchpad name required"
expect_rejected window-move-to-scratchpad "scratchpad name required"
expect_rejected "scratchpad-toggle missing" "unknown scratchpad"

# The pad holding the keyboard focus is the pad a nameless action names.
spawn "$TERM_A"
focus_window "$TERM_A"
"$UMBRIEL" msg window-move-to-scratchpad term > /dev/null
wait_for_field "$TERM_A" scratchpad term
"$UMBRIEL" msg scratchpad-toggle term > /dev/null
wait_for_field "$TERM_A" active true
"$UMBRIEL" msg scratchpad-toggle > /dev/null
wait_for_field "$TERM_A" active false

# A pad visible on the invoking output, with the keyboard on a window behind it, is the pad the action names.
"$UMBRIEL" msg scratchpad-toggle term > /dev/null
wait_for_field "$TERM_A" active true
focus_window "$PLAIN"
"$UMBRIEL" msg scratchpad-toggle > /dev/null
wait_for_field "$TERM_A" visible false

# A single defined pad is the pad a nameless action names, wherever the keyboard is.
write_config "$COMMON_CONFIG

[[scratchpad]]
name = \"term\""
"$UMBRIEL" msg config-reload > /dev/null
focus_window "$PLAIN"
"$UMBRIEL" msg window-move-to-scratchpad > /dev/null
wait_for_field "$PLAIN" scratchpad term
"$UMBRIEL" msg scratchpad-toggle > /dev/null
wait_for_field "$TERM_A" active true
