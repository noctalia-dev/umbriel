#!/usr/bin/env bash
# Scratchpad show actions leave an empty pad with capture_launches = false closed, so focus stays on the workspace window.
set -euo pipefail

readonly CLIENT="${UMBRIEL_UNMAP_CLIENT:-./build-debug/tests/unmap-client}"

cat >> "$UMBRIEL_CONFIG" <<'EOF'

[animation]
enabled = false

[[scratchpad]]
name = "closed"
capture_launches = false
EOF
"$UMBRIEL" msg config-reload > /dev/null

field() {
  "$UMBRIEL" windows --json | jq -r --arg title "$1" --arg key "$2" '.[] | select(.title == $title) | .[$key]'
}

wait_field() {
  local actual=
  for _ in $(seq 80); do
    actual=$(field "$1" "$2")
    [[ $actual == "$3" ]] && return 0
    sleep 0.05
  done
  echo "expected $1 $2=$3, got '$actual': $("$UMBRIEL" windows --json)"
  exit 1
}

"$CLIENT" empty-home 300 200 > "$UMBRIEL_RUNTIME_DIR/empty-home.log" 2>&1 &
wait_field empty-home active true

for action in scratchpad-toggle scratchpad-window-cycle scratchpad-window-show-next; do
  "$UMBRIEL" msg "$action" closed > /dev/null 2>&1 || true
  "$UMBRIEL" settle
  focused=$("$UMBRIEL" focused-window -j | jq -r .title)
  [[ $focused == empty-home ]] || {
    echo "$action opened the empty scratchpad and moved focus to '$focused': $("$UMBRIEL" windows --json)"
    exit 1
  }
done

echo "show actions left an empty scratchpad closed and focus on the workspace window"
