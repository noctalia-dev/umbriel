#!/usr/bin/env bash
# Unmapping a retained toplevel (e.g. minimize-to-tray) must not leave its shadow lingering on the workspace,
# neither immediately after the unmap commit nor after switching away and back to the workspace. Remapping the
# retained toplevel must restore its shadow.
set -euo pipefail

readonly IMAGE="$UMBRIEL_RUNTIME_DIR/unmap-shadow.png"
readonly REMAP_FIFO="$UMBRIEL_RUNTIME_DIR/remap.in"
mkfifo "$REMAP_FIFO"

cat >> "$UMBRIEL_CONFIG" <<'EOF'

[output.HEADLESS-1]
workspaces = 2

[colors]
backdrop = "#000000FF"
shadow = "#00FF00FF"

[appearance]
border_width = 0
outer_border_width = 0
corner_radius = 0

[appearance.shadow]
enabled = true
softness = 24
offset_x = 0
offset_y = 0

[layout]
gap = 40

[animation.windows_in]
enabled = false
[animation.windows_out]
enabled = false
[animation.windows_move]
enabled = false
[animation.workspaces]
enabled = false
EOF
"$UMBRIEL" msg config-reload > /dev/null

window_of() { "$UMBRIEL" windows --json | jq -c --arg title "$1" '.[] | select(.title == $title)'; }
active_ws_id() { "$UMBRIEL" workspaces --json | jq -r '.[] | select(.active) | .id'; }

exec 3<> "$REMAP_FIFO"
FILL_COLOR=0xFFFF0000 SET_WINDOW_GEOMETRY=1 REMAP_ON_STDIN=1 \
  "$UMBRIEL_UNMAP_CLIENT" "retained-toplevel" 400 300 <&3 > "$UMBRIEL_RUNTIME_DIR/retained-toplevel.log" 2>&1 &

for _ in $(seq 100); do
  [[ -n $(window_of "retained-toplevel") ]] && break
  sleep 0.025
done
[[ -n $(window_of "retained-toplevel") ]] || { echo "retained-toplevel never mapped"; exit 1; }

ws1_id=$(active_ws_id)
[[ -n $ws1_id ]] || { echo "failed to read active workspace id"; exit 1; }

green_pixels() {
  "$UMBRIEL" settle > /dev/null
  grim "$IMAGE"
  "$UMBRIEL_PIXEL_PROBE" "$IMAGE" count 'g > 0.15 && r < 0.05 && b < 0.05'
}

before=$(green_pixels)
if [[ $before -lt 100 ]]; then
  echo "expected visible shadow before unmap, got $before green pixels"
  exit 1
fi

"$UMBRIEL" msg window-close > /dev/null

for _ in $(seq 100); do
  if grep -q '^unmapped$' "$UMBRIEL_RUNTIME_DIR/retained-toplevel.log" \
      && [[ -z $(window_of "retained-toplevel") ]]; then
    break
  fi
  sleep 0.025
done
if ! grep -q '^unmapped$' "$UMBRIEL_RUNTIME_DIR/retained-toplevel.log" \
    || [[ -n $(window_of "retained-toplevel") ]]; then
  echo "retained-toplevel never finished unmapping"
  exit 1
fi

after_unmap=$(green_pixels)
if [[ $after_unmap -gt 0 ]]; then
  echo "shadow lingered after unmap: $after_unmap green pixels (before=$before)"
  exit 1
fi

"$UMBRIEL" msg workspace-switch --index 2 > /dev/null
ws2_id=$(active_ws_id)
if [[ -z $ws2_id || $ws2_id == "$ws1_id" ]]; then
  echo "expected workspace switch away from $ws1_id, got '$ws2_id'"
  exit 1
fi

"$UMBRIEL" msg workspace-switch --index 1 > /dev/null
returned_ws_id=$(active_ws_id)
if [[ $returned_ws_id != "$ws1_id" ]]; then
  echo "expected return to workspace $ws1_id, got '$returned_ws_id'"
  exit 1
fi

after_switch=$(green_pixels)
if [[ $after_switch -gt 0 ]]; then
  echo "shadow reappeared after workspace switch: $after_switch green pixels"
  exit 1
fi

printf 'r\n' >&3
for _ in $(seq 100); do
  [[ -n $(window_of "retained-toplevel") ]] && break
  sleep 0.025
done
[[ -n $(window_of "retained-toplevel") ]] || { echo "retained-toplevel never remapped"; exit 1; }

after_remap=$(green_pixels)
if [[ $after_remap -lt 100 ]]; then
  echo "expected shadow to return after remap, got $after_remap green pixels"
  exit 1
fi
