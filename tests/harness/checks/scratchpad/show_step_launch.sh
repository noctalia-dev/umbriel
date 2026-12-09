#!/usr/bin/env bash
# A window launched while the scratchpad shows one window joins the pad as the window on show, instead of joining it
# hidden.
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

for title in step-a step-b; do
  "$CLIENT" "$title" 300 200 > "$UMBRIEL_RUNTIME_DIR/$title.log" 2>&1 &
  wait_field "$title" active true
  "$UMBRIEL" msg window-move-to-scratchpad > /dev/null
  wait_field "$title" scratchpad default
done

"$UMBRIEL" msg scratchpad-window-cycle > /dev/null
"$UMBRIEL" settle
"$UMBRIEL" msg spawn "exec '$CLIENT' launched 300 200 > '$UMBRIEL_RUNTIME_DIR/launched.log' 2>&1" > /dev/null
wait_field launched active true
"$UMBRIEL" settle
windows=$("$UMBRIEL" windows --json)
jq -e '
  (.[] | select(.title == "launched") | .scratchpad == "default" and .visible)
  and ([.[] | select(.title | startswith("step-")) | .visible] | all(. == false))
' <<< "$windows" > /dev/null || {
  echo "the launch did not become the window on show: $windows"
  exit 1
}

echo "a launch while the scratchpad showed one window joined it as the window on show"
