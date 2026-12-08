#!/usr/bin/env bash
# A window launched while the scratchpad shows one window opens visibly on the workspace instead of joining the pad
# hidden. Launched while the pad shows every window, it still joins the pad and shows.
set -euo pipefail

readonly CLIENT="${UMBRIEL_UNMAP_CLIENT:-./build-debug/tests/unmap-client}"

cat >> "$UMBRIEL_CONFIG" <<'EOF'

[animation]
enabled = false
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

# `$1` is the launched window's title, `$2` the pad it should join, empty for the workspace.
launch() {
  "$UMBRIEL" msg spawn "exec '$CLIENT' '$1' 300 200 > '$UMBRIEL_RUNTIME_DIR/$1.log' 2>&1" > /dev/null
  wait_field "$1" active true
  [[ $(field "$1" scratchpad) == "$2" && $(field "$1" visible) == true ]] || {
    echo "$1 did not open visibly in '$2': $("$UMBRIEL" windows --json)"
    exit 1
  }
}

for title in step-a step-b; do
  "$CLIENT" "$title" 300 200 > "$UMBRIEL_RUNTIME_DIR/$title.log" 2>&1 &
  wait_field "$title" active true
  "$UMBRIEL" msg window-move-to-scratchpad > /dev/null
  wait_field "$title" scratchpad default
done

for action in scratchpad-window-cycle scratchpad-window-show-next; do
  "$UMBRIEL" msg "$action" > /dev/null
  "$UMBRIEL" settle
  launch "launched-${action#scratchpad-window-}" ""
  # Focus on the launched workspace window dismisses the modal pad, as a click behind it would.
  wait_field step-a visible false
done

"$UMBRIEL" msg scratchpad-toggle > /dev/null
wait_field step-a visible true
launch launched-all default

echo "a launch opened on the workspace while the pad showed one window, and joined it while it showed every window"
