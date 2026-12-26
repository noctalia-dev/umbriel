#!/usr/bin/env bash
# harness: xwayland=true
# A client can retain its windowed GTK frame extents while fullscreen.
set -euo pipefail
source "$UMBRIEL_HARNESS_LIB"

cat >> "$UMBRIEL_CONFIG" <<'CONFIG'

[animation]
enabled = false

[[window_rule]]
match.title = "^gtk-frame-extents$"
default_floating = true
CONFIG
"$UMBRIEL" msg config-reload > /dev/null

readonly title=gtk-frame-extents
readonly shot="$UMBRIEL_RUNTIME_DIR/fullscreen.png"
readonly log="$UMBRIEL_RUNTIME_DIR/gtk-frame-extents.log"
readonly control="$UMBRIEL_RUNTIME_DIR/gtk-frame-extents-control"
mkfifo "$control"
exec {control_fd}<>"$control"
GTK_FRAME_EXTENTS=1 "$UMBRIEL_XWAYLAND_FOCUS_CLIENT" "$title" <&"$control_fd" > "$log" 2>&1 &
await_window "$title"

# Wait for the extents tracker to apply the CARDINAL before entering fullscreen.
extents_applied() {
  local target_x x
  target_x=$(window_by_title "$title" | jq -r .x)
  printf 'geometry\n' >&"$control_fd"
  x=$(awk '/^geometry=[0-9]+ / {sub(/^geometry=/, "", $1); x = $1} END {print x}' "$log")
  [[ -n $x && $x -eq $((target_x - 32)) ]]
}
applied=false
for _ in $(seq 40); do
  if extents_applied; then
    applied=true
    break
  fi
  sleep 0.1
done
if [[ $applied == false ]]; then
  echo "windowed GTK frame extents were never applied: $(tail -5 "$log")"
  exit 1
fi
"$UMBRIEL" msg window-toggle-fullscreen > /dev/null

fullscreen_fills_output() {
  grim -o HEADLESS-1 "$shot" || return 1
  local x y red green blue
  for x in 4 1275; do
    for y in 4 715; do
      read -r red green blue < <("$UMBRIEL_PIXEL_PROBE" "$shot" pixel "$x" "$y")
      ((red > 240 && green > 240 && blue > 240)) || return 1
    done
  done
}
for _ in $(seq 30); do
  if fullscreen_fills_output; then
    echo "X11 fullscreen covers its output with a windowed GTK frame-extents property still set"
    exit 0
  fi
  sleep 0.1
done
echo "fullscreen did not cover the output corner with GTK frame extents set"
exit 1
