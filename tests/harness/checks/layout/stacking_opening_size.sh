#!/usr/bin/env bash
# An oversized client fits its complete frame, and client-driven size changes retain automatic centering.
set -euo pipefail
source "$(dirname "$UMBRIEL_HARNESS_LIB")/title_bar.sh"
cat >>"$UMBRIEL_CONFIG" <<'CONFIG'
[layout]
mode = "stacking"
client_maximize = "column"
[animation]
enabled = false
[appearance]
border_width = 0
outer_border_width = 0
[appearance.title_bar]
mode = "forced"
height = 28
[output.HEADLESS-1]
workspaces = 2
mode = "1280x720"
scale = 1.0
CONFIG
"$UMBRIEL" msg config-reload >/dev/null
mkfifo "$UMBRIEL_RUNTIME_DIR/size-control"
exec 9<>"$UMBRIEL_RUNTIME_DIR/size-control"
DECORATION_CONTROL=1 "$UMBRIEL_FRACTIONAL_CLIENT" automatic-size 1600 900 <&9 >"$UMBRIEL_RUNTIME_DIR/automatic-size.log" 2>&1 &
title_bar_wait_field automatic-size floating true
title_bar_wait_box automatic-size 1201x676+39+36
printf 'resize 640 360\n' >&9
title_bar_wait_box automatic-size 640x360+320+194
# Moving the window takes ownership of its position, so a later client resize must not re-center it.
"$UMBRIEL" msg window-move-to top_left 100 100 >/dev/null
title_bar_wait_box automatic-size 640x360+100+100
printf 'resize 500 300\n' >&9
title_bar_wait_box automatic-size 500x300+100+100
echo "large and client-resized floats fit and center without overriding manual placement"

"$UMBRIEL" msg window-close "$(title_bar_window automatic-size | jq -r .id)" > /dev/null
title_bar_wait_absent automatic-size
cat >> "$UMBRIEL_CONFIG" <<'CONFIG'
[colors.title_bar]
background = "#FF00FFFF"
background_unfocused = "#FF00FFFF"
[colors.border]
focused = "#00FF00FF"
unfocused = "#00FF00FF"
outer = "#00FF00FF"
[[window_rule]]
match.title = "^bounded-"
title_bar = "on"
border_width = 3
outer_border_width = 2
corner_radius = 0
[[window_rule]]
match.title = "^bounded-maximize$"
default_maximize = true
[[window_rule]]
match.title = "^bounded-(fraction|late|deferred|fixed)"
default_floating_size = { width = 1.0, height = 1.0 }
[[window_rule]]
match.title = "^bounded-half$"
default_floating_size = { width = 0.5, height = 0.5 }
[[window_rule]]
match.title = "^bounded-pixels$"
default_floating_size = { width = 1.0, height = 1.0 }
default_floating_size_px = { width = 1280, height = 720 }
[[window_rule]]
match.title = "^bounded-deferred$"
default_workspace = 2
default_floating = false
[[workspace]]
index = 2
layout.mode = "scrolling"
CONFIG
"$UMBRIEL" msg config-reload > /dev/null

spawn_bounded() {
  XDG_DECORATION=server LOG_CONFIGURES=1 "$UMBRIEL_FRACTIONAL_CLIENT" "$1" 480 300 \
    > "$UMBRIEL_RUNTIME_DIR/$1.log" 2>&1 &
  title_bar_wait_field "$1" floating true
  "$UMBRIEL" settle
}

check_frame() {
  local title=$1 top=${2:-0} scale=${3:-1} image=$UMBRIEL_RUNTIME_DIR/frame.png x y w h r g b sx sy
  read -r x y w h < <(title_bar_window "$title" | jq -r '[.x, .y, .w, .h] | @tsv')
  ((x >= 5 && y >= top + 33 && x + w + 5 <= 1280 && y + h + 5 <= 720)) \
    || { echo "$title: frame escaped the usable area: $w $h $x $y (top $top)"; exit 1; }
  grim "$image"
  read -r sx sy < <(awk -v x="$((x + 20))" -v y="$((y - 14))" -v scale="$scale" 'BEGIN {printf "%d %d\n", x * scale, y * scale}')
  read -r r g b < <("$UMBRIEL_PIXEL_PROBE" "$image" pixel "$sx" "$sy")
  ((r > 240 && g < 15 && b > 240)) || { echo "$title: title bar is missing: $r $g $b"; exit 1; }
  read -r sx sy < <(awk -v x="$((x + w + 2))" -v y="$((y + h + 2))" -v scale="$scale" 'BEGIN {printf "%d %d\n", x * scale, y * scale}')
  read -r r g b < <("$UMBRIEL_PIXEL_PROBE" "$image" pixel "$sx" "$sy")
  ((r < 15 && g > 240 && b < 15)) || { echo "$title: lower frame corner is missing: $r $g $b"; exit 1; }
}

spawn_bounded bounded-maximize
title_bar_wait_box bounded-maximize 1264x676+8+36
first=$(sed -n '/^configure /{p;q;}' "$UMBRIEL_RUNTIME_DIR/bounded-maximize.log")
[[ $first == 'configure 1264x676' ]] || { echo "opening maximize sent the wrong configure: $first"; exit 1; }
check_frame bounded-maximize
opening=$(title_bar_window bounded-maximize | jq -r '[.x, .y, .w, .h] | @tsv')
"$UMBRIEL" msg window-toggle-maximize > /dev/null
"$UMBRIEL" msg window-toggle-maximize > /dev/null
"$UMBRIEL" settle
[[ $(title_bar_window bounded-maximize | jq -r '[.x, .y, .w, .h] | @tsv') == "$opening" ]] \
  || { echo 'opening and manual maximize used different frame bounds'; exit 1; }
"$UMBRIEL" msg window-close "$(title_bar_window bounded-maximize | jq -r .id)" > /dev/null
title_bar_wait_absent bounded-maximize

for kind in fraction half pixels; do
  title=bounded-$kind
  spawn_bounded "$title"
  case $kind in
    fraction) expected=1270x682+5+33 ;;
    half) expected=640x360+320+194 ;;
    pixels) expected=1280x720+5+33 ;;
  esac
  title_bar_wait_box "$title" "$expected"
  if [[ $kind != pixels ]]; then check_frame "$title"; fi
  first=$(sed -n '/^configure /{p;q;}' "$UMBRIEL_RUNTIME_DIR/$title.log")
  [[ $first == "configure ${expected%%+*}" ]] \
    || { echo "$title: wrong opening configure: $first"; exit 1; }
  "$UMBRIEL" msg window-close "$(title_bar_window "$title" | jq -r .id)" > /dev/null
  title_bar_wait_absent "$title"
done

XDG_DECORATION=server TITLE_AFTER_CONFIGURE=bounded-late-before "$UMBRIEL_FRACTIONAL_CLIENT" late-before 480 300 \
  > "$UMBRIEL_RUNTIME_DIR/late-before.log" 2>&1 &
title_bar_wait_box bounded-late-before 1270x682+5+33
"$UMBRIEL" settle
check_frame bounded-late-before
"$UMBRIEL" msg window-close "$(title_bar_window bounded-late-before | jq -r .id)" > /dev/null
title_bar_wait_absent bounded-late-before

mkfifo "$UMBRIEL_RUNTIME_DIR/title-control"
exec {title_fd}<>"$UMBRIEL_RUNTIME_DIR/title-control"
TITLE_AFTER_MAP=bounded-late-after RESIZE_FILL_COLOR=0xFF0000FF "$UMBRIEL_UNMAP_CLIENT" late-after 480 300 <&"$title_fd" \
  > "$UMBRIEL_RUNTIME_DIR/late-after.log" 2>&1 &
await_window late-after
printf t >&"$title_fd"
title_bar_wait_box bounded-late-after 1270x682+5+33
"$UMBRIEL" settle
check_frame bounded-late-after
"$UMBRIEL" msg window-close "$(title_bar_window bounded-late-after | jq -r .id)" > /dev/null
title_bar_wait_absent bounded-late-after

mkfifo "$UMBRIEL_RUNTIME_DIR/fullscreen-title-control"
exec {fullscreen_fd}<>"$UMBRIEL_RUNTIME_DIR/fullscreen-title-control"
log=$UMBRIEL_RUNTIME_DIR/fullscreen-title.log
REQUEST_FULLSCREEN_BEFORE_INITIAL_COMMIT=1 TITLE_AFTER_MAP=bounded-late-fullscreen LOG_CONFIGURES=1 \
  RESIZE_FILL_COLOR=0xFF0000FF "$UMBRIEL_UNMAP_CLIENT" late-fullscreen 480 300 <&"$fullscreen_fd" > "$log" 2>&1 &
title_bar_wait_field late-fullscreen fullscreen true
"$UMBRIEL" settle
states=$(events "$log" configured-state=)
printf t >&"$fullscreen_fd"
await_window bounded-late-fullscreen
"$UMBRIEL" settle
title_bar_wait_box bounded-late-fullscreen 1280x720+0+0
title_bar_wait_field bounded-late-fullscreen fullscreen true
title_bar_wait_field bounded-late-fullscreen title_bar false
awk -v skip="$states" '
  /^configured-state=/ { if (++n > skip && $0 != "configured-state=1280x720 fullscreen") bad = 1 }
  END { exit bad }
' "$log" || { echo "a late floating rule resized fullscreen content: $(cat "$log")"; exit 1; }
"$UMBRIEL" msg window-close "$(title_bar_window bounded-late-fullscreen | jq -r .id)" > /dev/null
title_bar_wait_absent bounded-late-fullscreen

for size in '300 200' '1400 800'; do
  read -r width height <<< "$size"
  FIXED_SIZE=1 "$UMBRIEL_SUBSURFACE_CLIENT" bounded-fixed "$width" "$height" \
    > "$UMBRIEL_RUNTIME_DIR/fixed.log" 2>&1 &
  fixed_pid=$!
  title_bar_wait_field bounded-fixed w "$width"
  title_bar_wait_field bounded-fixed h "$height"
  "$UMBRIEL" settle
  first=$(sed -n '/^first-configure /{p;q;}' "$UMBRIEL_RUNTIME_DIR/fixed.log")
  [[ $first == "first-configure $width $height windowed" ]] \
    || { echo "client size constraints were overridden: $first"; exit 1; }
  kill "$fixed_pid"
  title_bar_wait_absent bounded-fixed
done

XDG_DECORATION=server "$UMBRIEL_FRACTIONAL_CLIENT" bounded-deferred 480 300 > "$UMBRIEL_RUNTIME_DIR/deferred.log" 2>&1 &
title_bar_wait_field bounded-deferred floating false
"$UMBRIEL" msg workspace-switch --index 2 > /dev/null
"$UMBRIEL" msg window-focus-warp "$(title_bar_window bounded-deferred | jq -r .id)" > /dev/null
"$UMBRIEL" msg window-toggle-floating > /dev/null
title_bar_wait_box bounded-deferred 1270x682+5+33
"$UMBRIEL" settle
check_frame bounded-deferred
"$UMBRIEL" msg window-close "$(title_bar_window bounded-deferred | jq -r .id)" > /dev/null
title_bar_wait_absent bounded-deferred

"$UMBRIEL" msg workspace-switch --index 1 > /dev/null
sed -i 's/^mode = "1280x720"$/mode = "1600x900"/;s/^scale = 1[.]0$/scale = 1.25/' "$UMBRIEL_CONFIG"
"$UMBRIEL" msg config-reload > /dev/null
"$UMBRIEL_LAYER_CLIENT" HEADLESS-1 96 > "$UMBRIEL_RUNTIME_DIR/panel.log" 2>&1 &
await_lines "$UMBRIEL_RUNTIME_DIR/panel.log" ready 1 0.025
"$UMBRIEL" settle
spawn_bounded bounded-fraction-scaled
title_bar_wait_box bounded-fraction-scaled 1270x586+5+129
check_frame bounded-fraction-scaled 96 1.25

echo 'opening and deferred fractional frames fit, including scaled exclusive zones; smaller fractions, pixels, and client limits retain their dimensions'
