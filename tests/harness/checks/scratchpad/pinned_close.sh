#!/usr/bin/env bash
# A pinned window stacks above a modal scratchpad, and focusing it leaves the pad shown. Closing it while it holds the
# keyboard hands focus back to the pad, not to the workspace window behind it, which would dismiss the pad.
set -euo pipefail

readonly CLIENT="${UMBRIEL_UNMAP_CLIENT:-./build-debug/tests/unmap-client}"
readonly BEHIND=pinned-close-behind
readonly PAD=pinned-close-pad
readonly PINNED=pinned-close-pinned

cat >> "$UMBRIEL_CONFIG" <<'EOF'

[animation]
enabled = false

[input.focus]
follows_mouse = "off"

[[scratchpad]]
name = "pad"

[[window_rule]]
match.title = "^pinned-close-(behind|pad)$"
default_floating = true
default_floating_size_px = { width = 400, height = 300 }

[[window_rule]]
match.title = "^pinned-close-pinned$"
default_floating = true
default_floating_size_px = { width = 300, height = 200 }
default_pinned = true
EOF
"$UMBRIEL" msg config-reload > /dev/null

windows() { "$UMBRIEL" windows --json; }

field_of() {
  windows | jq -r --arg title "$1" --arg field "$2" '.[] | select(.title == $title) | .[$field]'
}

wait_for_field() {
  local title=$1 field=$2 expected=$3 actual=
  for _ in $(seq 80); do
    actual=$(field_of "$title" "$field")
    [[ $actual == "$expected" ]] && return 0
    sleep 0.05
  done
  echo "expected '$title' field '$field' to be '$expected', got '$actual': $(windows)"
  exit 1
}

"$CLIENT" "$BEHIND" 400 300 > "$UMBRIEL_RUNTIME_DIR/$BEHIND.log" 2>&1 &
wait_for_field "$BEHIND" active true
"$CLIENT" "$PAD" 400 300 > "$UMBRIEL_RUNTIME_DIR/$PAD.log" 2>&1 &
wait_for_field "$PAD" active true
"$UMBRIEL" msg window-move-to-scratchpad pad > /dev/null
wait_for_field "$PAD" scratchpad pad
"$UMBRIEL" msg scratchpad-toggle pad > /dev/null
wait_for_field "$PAD" visible true
wait_for_field "$PAD" active true

# A pinned window opening over the pad takes focus and leaves the pad shown.
"$CLIENT" "$PINNED" 300 200 > "$UMBRIEL_RUNTIME_DIR/$PINNED.log" 2>&1 &
wait_for_field "$PINNED" pinned true
wait_for_field "$PINNED" active true
[[ $(field_of "$PAD" visible) == true ]] || {
  echo "a pinned window taking focus closed the modal scratchpad: $(windows)"
  exit 1
}

# Closing it gives the keyboard back to the pad, which stays shown.
kill "$(field_of "$PINNED" pid)"
wait_for_field "$PAD" active true
[[ $(field_of "$PAD" visible) == true && $(field_of "$BEHIND" active) == false ]] || {
  echo "closing the pinned window closed the modal scratchpad or focused the window behind: $(windows)"
  exit 1
}

echo "a pinned window closing over a modal scratchpad handed focus back to it"
