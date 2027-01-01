#!/usr/bin/env bash
# Renderer replacement invalidates every client texture. The wallpaper-like
# layer and windows that never submit another buffer must still be re-imported
# when their scene nodes are rendered, including on a later workspace switch.
set -euo pipefail
source "$UMBRIEL_HARNESS_LIB"

cat >> "$UMBRIEL_CONFIG" <<'CONFIG'

[animation]
enabled = false
[appearance]
border_width = 0
outer_border_width = 0
corner_radius = 0
[appearance.title_bar]
mode = "off"
[appearance.shadow]
enabled = false
[appearance.blur]
enabled = false

[[window_rule]]
match.title = "^static-"
default_floating = true
CONFIG
"$UMBRIEL" msg config-reload > /dev/null
"$UMBRIEL" settle > /dev/null

readonly IMAGE="$UMBRIEL_RUNTIME_DIR/static-surface.png"
capture() {
  rm -f "$IMAGE" "$IMAGE.part"
  "$UMBRIEL" msg screenshot-output HEADLESS-1 --pipe "cat > '$IMAGE.part' && mv '$IMAGE.part' '$IMAGE'" > /dev/null
  for _ in $(seq 200); do
    [[ -s $IMAGE ]] && return 0
    sleep 0.02
  done
  echo "no image from screenshot-output"
  return 1
}

count() {
  "$UMBRIEL_PIXEL_PROBE" "$IMAGE" count "$1"
}

has_surface() {
  local predicate=$1 label=$2 pixels
  pixels=$(count "$predicate")
  if ((pixels < 1000)); then
    echo "$label has only $pixels matching pixels after renderer replacement"
    return 1
  fi
}

readonly BACKGROUND='(r > 0.04 && r < 0.1 && g > 0.1 && g < 0.17 && b > 0.16 && b < 0.24)'
readonly RED='(r > 0.9 && g < 0.1 && b < 0.1)'
readonly BLUE='(b > 0.9 && r < 0.1 && g < 0.1)'

readonly LAYER_LOG="$UMBRIEL_RUNTIME_DIR/static-background.log"
mkfifo "$UMBRIEL_RUNTIME_DIR/static-background.control"
exec {layer_fd}<>"$UMBRIEL_RUNTIME_DIR/static-background.control"
LAYER_CONTROL=1 "$UMBRIEL_LAYER_CLIENT" HEADLESS-1 0 <&"$layer_fd" > "$LAYER_LOG" 2>&1 &
await_lines "$LAYER_LOG" ready 1
# wlroots applies this same-size SHM replacement in place, keeping the
# client-buffer's original source pointer. Recovery must use this newer buffer.
printf 'color updated FF112233\n' >&"$layer_fd"
await_lines "$LAYER_LOG" 'done updated' 1
"$UMBRIEL" settle

OPAQUE_BUFFER=1 FILL_COLOR=0xFFFF0000 "$UMBRIEL_UNMAP_CLIENT" static-red 420 260 \
  > "$UMBRIEL_RUNTIME_DIR/static-red.log" 2>&1 &
await_window static-red
"$UMBRIEL" settle

"$UMBRIEL" msg workspace-switch --index 2 > /dev/null
"$UMBRIEL" settle
OPAQUE_BUFFER=1 FILL_COLOR=0xFF0000FF "$UMBRIEL_UNMAP_CLIENT" static-blue 420 260 \
  > "$UMBRIEL_RUNTIME_DIR/static-blue.log" 2>&1 &
await_window static-blue
"$UMBRIEL" settle
"$UMBRIEL" msg workspace-switch --index 1 > /dev/null
"$UMBRIEL" settle

readonly LOG_MARK=$(($(wc -l < "$UMBRIEL_LOG") + 1))
"$UMBRIEL" renderer-recover > /dev/null
await_lines "$UMBRIEL_LOG" '.*renderer recreated' 1
"$UMBRIEL" settle

capture
has_surface "$RED" "the static window on the active workspace"
has_surface "$BACKGROUND" "the static background layer"

"$UMBRIEL" msg workspace-switch --index 2 > /dev/null
"$UMBRIEL" settle
capture
has_surface "$BLUE" "the static window recovered when its workspace appeared"
has_surface "$BACKGROUND" "the static background layer after switching"
if (($(count "$RED") != 0)); then
  echo "the inactive workspace's static window left pixels behind"
  exit 1
fi

"$UMBRIEL" renderer-recover > /dev/null
await_lines "$UMBRIEL_LOG" '.*renderer recreated' 2
"$UMBRIEL" settle
capture
has_surface "$BLUE" "the static window after a second renderer replacement"
has_surface "$BACKGROUND" "the static background layer after a second renderer replacement"

"$UMBRIEL" msg workspace-switch --index 1 > /dev/null
"$UMBRIEL" settle
capture
has_surface "$RED" "the original static window after switching back"

if tail -n +"$LOG_MARK" "$UMBRIEL_LOG" | grep -q 'Shared composition buffer was not fully initialized'; then
  echo "renderer replacement left the composition buffer with stale client textures"
  exit 1
fi
