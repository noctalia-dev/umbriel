#!/usr/bin/env bash
# harness: outputs=2
# Two windows share a title and app id. Close the background one by its handle, then by its exact window id.
set -euo pipefail
source "$UMBRIEL_HARNESS_LIB"

second="$UMBRIEL_RUNTIME_DIR/second.log"
export APP_ID=foreign-close
"$UMBRIEL_UNMAP_CLIENT" Duplicate > "$UMBRIEL_RUNTIME_DIR/first.log" 2>&1 &
await_window Duplicate
first_id=$(window_by_title Duplicate | jq -er .id)
"$UMBRIEL" msg output-focus-next > /dev/null

# The client redraws on the first close so both requests can target the same live window.
REDRAW_ON_CLOSE=once "$UMBRIEL_UNMAP_CLIENT" Duplicate > "$second" 2>&1 &
await_lines "$second" keyboard-enter 1
read -r target_id output < <(window_by_title Duplicate | jq -r --arg id "$first_id" \
  'select(.id != $id) | [.id, .output] | @tsv')
"$UMBRIEL" msg window-focus "$first_id" > /dev/null
"$UMBRIEL" settle

assert_first_active() {
  local windows
  windows=$("$UMBRIEL" windows --json)
  jq -e --arg id "$first_id" --arg output "$output" \
    'any(.[]; .id == $id and .active and .output != $output)' <<< "$windows" > /dev/null \
    || { echo "expected the twin on the other output to stay active: $windows"; exit 1; }
}

assert_first_active
"$UMBRIEL_FOREIGN_TOPLEVEL_CLIENT" Duplicate "$output" close
await_lines "$second" 'redrawn$' 1
assert_first_active
"$UMBRIEL" msg window-close "$target_id" > /dev/null
await_lines "$second" 'unmapped$' 1
assert_first_active

echo "handle and window-id close requests reached only the selected background window"
