#!/usr/bin/env bash
# Scratchpad show actions leave an empty pad with open_when_empty = false closed: focus stays on the workspace window
# and the next launch tiles there.
set -euo pipefail

readonly CLIENT="${UMBRIEL_UNMAP_CLIENT:-./build-debug/tests/unmap-client}"

cat >> "$UMBRIEL_CONFIG" <<'EOF'

[animation]
enabled = false

[[scratchpad]]
name = "closed"
open_when_empty = false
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
  title="empty-${action#scratchpad-}"
  "$UMBRIEL" msg spawn "exec '$CLIENT' '$title' 300 200 > '$UMBRIEL_RUNTIME_DIR/$title.log' 2>&1" > /dev/null
  wait_field "$title" active true
  [[ $(field "$title" scratchpad) == "" && $(field "$title" floating) == false ]] || {
    echo "$action opened the empty scratchpad, so $title launched into it: $("$UMBRIEL" windows --json)"
    exit 1
  }
done

echo "show actions left an empty scratchpad closed and launches tiled on the workspace"
