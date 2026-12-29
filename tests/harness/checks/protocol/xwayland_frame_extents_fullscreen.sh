#!/usr/bin/env bash
# harness: xwayland=true
# GTK frame extents reserve padding in ordinary windows and are ignored in both fullscreen modes.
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
readonly log="$UMBRIEL_RUNTIME_DIR/gtk-frame-extents.log"
readonly control="$UMBRIEL_RUNTIME_DIR/gtk-frame-extents-control"
mkfifo "$control"
exec {control_fd}<>"$control"
GTK_FRAME_EXTENTS=1 "$UMBRIEL_XWAYLAND_FOCUS_CLIENT" "$title" <&"$control_fd" > "$log" 2>&1 &
await_window "$title"
await_lines "$log" "focus in window=$title" 1

check_geometry() {
  local stage=$1 width=$2 height=$3 margin=$4
  local state x y w h expected actual before
  for _ in $(seq 30); do
    state=$(window_by_title "$title")
    read -r x y w h < <(jq -r '[.x,.y,.w,.h] | @tsv' <<< "$state")
    expected="$((x - margin)) $((y - margin)) $((width + 2 * margin)) $((height + 2 * margin))"
    before=$(events "$log" 'geometry=')
    printf 'geometry\n' >&"$control_fd"
    await_lines "$log" 'geometry=' "$((before + 1))" 0.02
    actual=$(awk -F= '/^geometry=/ {value = $2} END {print value}' "$log")
    if [[ $w -eq $width && $h -eq $height && $actual == "$expected" ]]; then
      return
    fi
  done
  echo "$stage: expected layout ${width}x${height} and X geometry $expected, got layout ${w}x${h} and X geometry $actual"
  return 1
}

fills_content() {
  local shot=$1 x=$2 y=$3 w=$4 h=$5 px py red green blue
  grim -o HEADLESS-1 "$shot" || return 1
  for px in "$((x + 4))" "$((x + w - 5))"; do
    for py in "$((y + 4))" "$((y + h - 5))"; do
      read -r red green blue < <("$UMBRIEL_PIXEL_PROBE" "$shot" pixel "$px" "$py")
      ((red > 240 && green > 240 && blue > 240)) || return 1
    done
  done
}

check_pixels() {
  local stage=$1 x y w h
  read -r x y w h < <(window_by_title "$title" | jq -r '[.x,.y,.w,.h] | @tsv')
  for _ in $(seq 30); do
    if fills_content "$UMBRIEL_RUNTIME_DIR/$stage.png" "$x" "$y" "$w" "$h"; then
      return
    fi
  done
  echo "$stage: white X11 content did not fill ${w}x${h} at ($x,$y)"
  return 1
}

# The client maps a 480×360 X window including 32 px of padding on each edge.
check_geometry windowed 416 296 32
check_pixels windowed

"$UMBRIEL" msg window-toggle-windowed-fullscreen > /dev/null
window_by_title "$title" | jq -e '.windowed_fullscreen and (.fullscreen | not)' > /dev/null
check_geometry windowed-fullscreen 416 296 0
check_pixels windowed-fullscreen

"$UMBRIEL" msg window-toggle-windowed-fullscreen > /dev/null
check_geometry restored 416 296 32
check_pixels restored

"$UMBRIEL" msg window-toggle-fullscreen > /dev/null
check_geometry fullscreen 1280 720 0
check_pixels fullscreen

echo "X11 opens at its requested size, fills its content box, and ignores retained GTK frame extents in both fullscreen modes"
